#!/usr/bin/env python3
"""Reproducible benchmark for graphdb.

Builds a graph inside one explicit transaction, compacts it to a snapshot and
measures indexed lookups, label scans, aggregates, traversal, reopen and
rollback. Run with: python3 tests/bench.py ./graphdb
"""
import os
import random
import shutil
import subprocess
import sys
import tempfile
import time

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "./graphdb")
TMP = tempfile.mkdtemp(prefix="graphdb-bench-")
DB = os.path.join(TMP, "db")
N_NODES = 3000
N_EDGES = 9000
N_LOOKUPS = 200
GROUPS = ["eng", "ops", "sales", "support", "design"]


def run(args, stdin=None, check=True):
    t0 = time.perf_counter()
    p = subprocess.run([BIN] + args, input=stdin, capture_output=True, text=True)
    dt = time.perf_counter() - t0
    if check and p.returncode != 0:
        raise SystemExit("command failed: %s\n%s%s" % (" ".join(args), p.stdout, p.stderr))
    return dt, p.stdout, p.stderr


def dir_size(path):
    total = 0
    for root, _, files in os.walk(path):
        for f in files:
            total += os.path.getsize(os.path.join(root, f))
    return total


def mib(n):
    return n / (1024.0 * 1024.0)


random.seed(20241218)
try:
    # ---- build graph in a single explicit transaction ----
    lines = ["BEGIN;"]
    for i in range(N_NODES):
        lines.append("CREATE (n:Person {name: 'p%04d', age: %d, grp: '%s'});" %
                     (i, 18 + random.randrange(50), GROUPS[i % len(GROUPS)]))
    first_src = None
    for i in range(N_EDGES):
        a = random.randrange(N_NODES)
        b = random.randrange(N_NODES)
        if first_src is None:
            first_src = a
        lines.append("MATCH (a:Person {name: 'p%04d'}), (b:Person {name: 'p%04d'}) "
                     "CREATE (a)-[:KNOWS {since: %d}]->(b);" % (a, b, 2000 + i % 25))
    lines.append("COMMIT;")
    script = os.path.join(TMP, "load.gdb")
    with open(script, "w") as f:
        f.write("\n".join(lines) + "\n")
    t_load, out, err = run([DB, "exec", script])
    assert out.count("OK: commit") == 1, out[-200:]
    load_bytes = dir_size(DB)
    print("bulk_load: %d nodes, %d edges in %.3fs -> %.0f nodes/s, %.0f edges/s (store %.2f MiB, auto-compacted)" %
          (N_NODES, N_EDGES, t_load, N_NODES / t_load, N_EDGES / t_load, mib(load_bytes)))

    # ---- compact to snapshot and reopen ----
    t_compact, out, err = run([DB, "compact"])
    snap_bytes = dir_size(DB)
    t_reopen, out, err = run([DB, "query", "MATCH (n:Person) RETURN count(*)"])
    print("compact: %.3fs, snapshot+store %.2f MiB; reopen+count: %.3fs (%s)" %
          (t_compact, mib(snap_bytes), t_reopen, out.strip().splitlines()[-2]))
    t_check, out, err = run([DB, "check"])
    print("check: %.3fs (%s)" % (t_check, out.strip()))

    # ---- indexed equality lookups (200 in one session) ----
    qs = os.path.join(TMP, "lookups.gdb")
    with open(qs, "w") as f:
        f.write("BEGIN;\n")
        for k in range(N_LOOKUPS):
            f.write("MATCH (n:Person {name: 'p%04d'}) RETURN n.name, n.age;\n" %
                    random.randrange(N_NODES))
        f.write("COMMIT;\n")
    t_lookup, out, err = run([DB, "exec", qs])
    assert out.count("(1 row)") == N_LOOKUPS, out[-300:]
    print("indexed_lookup: %d lookups by name=value in %.3fs -> %.3f ms each" %
          (N_LOOKUPS, t_lookup, t_lookup / N_LOOKUPS * 1000))

    # ---- label-indexed scan with filter and aggregate (20 in one session) ----
    reps = 20
    rs = os.path.join(TMP, "reps.gdb")
    with open(rs, "w") as f:
        f.write("BEGIN;\n")
        for _ in range(reps):
            f.write("MATCH (n:Person) WHERE n.age > 55 RETURN count(*);\n")
        f.write("COMMIT;\n")
    t_scan, out, _ = run([DB, "exec", rs])
    cnt = out.strip().splitlines()[-3]
    print("label_scan_aggregate: %d nodes filtered in %.3f ms per query (result %s rows, %d reps)" %
          (N_NODES, t_scan / reps * 1000, cnt, reps))

    # ---- property-indexed equality query ----
    grs = os.path.join(TMP, "grp.gdb")
    with open(grs, "w") as f:
        f.write("BEGIN;\n")
        for _ in range(reps):
            f.write("MATCH (n:Person) WHERE n.grp = 'eng' RETURN count(*);\n")
        f.write("COMMIT;\n")
    t_grp, out, _ = run([DB, "exec", grs])
    print("property_index_lookup: grp='eng' count=%s in %.3f ms per query (%d reps)" %
          (out.strip().splitlines()[-3], t_grp / reps * 1000, reps))

    # ---- one-hop traversal from a single start node ----
    src = "p%04d" % first_src
    trs = os.path.join(TMP, "trav.gdb")
    with open(trs, "w") as f:
        f.write("BEGIN;\n")
        for _ in range(reps):
            f.write("MATCH (a:Person {name: '%s'})-[:KNOWS]->(b) RETURN b.name;\n" % src)
        f.write("COMMIT;\n")
    t_trav, out, _ = run([DB, "exec", trs])
    rows = out.strip().splitlines()[-3]
    print("one_hop_traversal: %s has %s outgoing neighbours in %.3f ms per query" %
          (src, rows, t_trav / reps * 1000))

    # ---- two-hop count from one node ----
    t_trav2, out, _ = run([DB, "query", "MATCH (a:Person {name: '%s'})-[:KNOWS]->(b)-[:KNOWS]->(c) RETURN count(*)" % src])
    print("two_hop_count_query (single process): count=%s in %.3f ms" %
          (out.strip().splitlines()[-2], t_trav2 * 1000))

    # ---- rollback of a batch of writes ----
    tx = ["BEGIN;"] + ["CREATE (n:Temp {v: %d});" % i for i in range(1000)] + ["ROLLBACK;"]
    t_rb, out, _ = run([DB, "shell"], stdin="\n".join(tx) + "\n")
    _, cnt_out, _ = run([DB, "query", "MATCH (n:Temp) RETURN count(*)"])
    print("rollback_1000_creates: %.3fs (temp nodes after rollback: %s)" %
          (t_rb, cnt_out.strip().splitlines()[-1]))
finally:
    shutil.rmtree(TMP, ignore_errors=True)
