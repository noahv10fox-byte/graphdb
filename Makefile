CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -Iinclude
all: graphdb
graphdb: src/graphdb.c src/main.c include/graphdb.h
	$(CC) $(CFLAGS) src/graphdb.c src/main.c -o graphdb
clean:
	rm -f graphdb
