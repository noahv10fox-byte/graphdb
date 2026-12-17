#!/bin/sh
set -e
rm -rf /tmp/gdb; mkdir /tmp/gdb
./graphdb /tmp/gdb query "CREATE NODE person name=Alice"
./graphdb /tmp/gdb query "CREATE NODE person name=Bob"
./graphdb /tmp/gdb query "MATCH (a:person {name:Alice}) CREATE (a)-[:KNOWS]->(b:person {name:Bob})"
./graphdb /tmp/gdb query "MATCH (x:person)-[:KNOWS]->(y) RETURN x.name, y.name"
echo "graphdb test passed"
