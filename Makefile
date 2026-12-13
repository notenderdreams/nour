# Bootstraps bin/nour with the system compiler. After that, Nour builds itself (`make self`).

# Vendored BLAKE3, portable implementation only.
BLAKE3_SRC   := $(wildcard third_party/blake3/*.c)
BLAKE3_FLAGS := -Ithird_party/blake3 -DBLAKE3_NO_SSE2 -DBLAKE3_NO_SSE41 -DBLAKE3_NO_AVX2 \
                -DBLAKE3_NO_AVX512 -DBLAKE3_USE_NEON=0

CFLAGS  := -O2 -Wall -Wextra -std=c11 -I. -I.nour -Iinclude -Inour-core -Inour-lsp -Inour-cli \
           -D_POSIX_C_SOURCE=200809L
LDFLAGS := -ldl
# CI sets EXTRA_CFLAGS=-Werror.
CFLAGS  += $(EXTRA_CFLAGS)

SRC := $(wildcard nour-core/*.c nour-lsp/*.c nour-cli/*.c) $(BLAKE3_SRC)
HDR := $(wildcard nour-core/*.h nour-lsp/*.h nour-cli/*.h third_party/blake3/*.h)
GEN := nour-core/nour_header.h .nour/nour/config.h

.PHONY: build gen run sandbox-test self test test-bless clean fmt
.DEFAULT_GOAL := build

build: bin/nour

gen: $(GEN)

bin/nour: $(SRC) $(HDR) $(GEN)
	@mkdir -p bin
	$(CC) $(CFLAGS) $(BLAKE3_FLAGS) $(SRC) -o $@ $(LDFLAGS)
	ln -sf bin/nour nour

nour-core/nour_header.h: include/nour.h include/nour/test.h
	xxd -i include/nour.h > $@
	xxd -i include/nour/test.h >> $@

# Stands in for the header Nour generates, so the first build can include it.
# Depends on the Makefile because its contents live here.
.nour/nour/config.h: Makefile
	@mkdir -p $(@D)
	printf '/* Bootstrap config header */\n#pragma once\n#define NOUR_PKG_NAME "nour"\n#define NOUR_PKG_VERSION "0.1.0"\n#define NOUR_PKG_VERSION_MAJOR 0\n#define NOUR_PKG_VERSION_MINOR 1\n#define NOUR_PKG_VERSION_PATCH 0\n#define NOUR_TARGET_NAME "nour"\n#define NOUR_PROFILE_DEBUG 1\n' > $@

run: build
	./bin/nour run sandbox

# The sandbox's tests fail on purpose, so this is for looking at output, not for CI.
sandbox-test: build
	-./bin/nour test -C sandbox $(ARGS)

self: build
	./bin/nour build

test: build
	./bin/nour test

test-bless: build
	NOUR_TEST_BLESS=1 ./bin/nour test -f 'Snapshots.*'

clean:
	rm -rf bin build sandbox/build nour tests/fixtures/*/actual.c .nour sandbox/.nour

fmt:
	python3 scripts/fmt.py
