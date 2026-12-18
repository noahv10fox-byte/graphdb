CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -Iinclude
ifdef ASAN
CFLAGS += -g -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif
SRC = src/util.c src/lexer.c src/parser.c src/storage.c src/match.c src/exec.c src/exec_return.c src/run.c
HDR = include/graphdb.h src/gdb_internal.h

all: graphdb

graphdb: $(SRC) src/main.c $(HDR)
	$(CC) $(CFLAGS) $(SRC) src/main.c -o graphdb $(LDFLAGS)

build/test_graphdb: tests/test_graphdb.c $(SRC) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) tests/test_graphdb.c $(SRC) -o build/test_graphdb $(LDFLAGS)

build/test_fuzz: tests/test_fuzz.c $(SRC) $(HDR)
	@mkdir -p build
	$(CC) $(CFLAGS) tests/test_fuzz.c $(SRC) -o build/test_fuzz $(LDFLAGS)

test: graphdb build/test_graphdb
	./build/test_graphdb
	bash tests/integration.sh ./graphdb

fuzz: build/test_fuzz
	./build/test_fuzz

bench: graphdb
	python3 tests/bench.py ./graphdb

clean:
	rm -rf graphdb build

.PHONY: all test fuzz bench clean
