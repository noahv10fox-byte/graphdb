# graphdb

A disk-backed graph database in C.

## Features

- Persistent graph storage
- Property graph model
- Basic Cypher-like queries
- Traversal support

## Build

```
make
```

## Test

```
sh tests/test_basic.sh
```

## Limits

- Single writer
- Limited query optimizer
- No distributed mode

## Showcase

```
$ sh tests/test_basic.sh
graphdb test passed
```
