# openfsd — single C99 binary.
#
#   make            build ./openfsd
#   make test       build and run unit tests
#   make asan       unit tests under AddressSanitizer + UBSan
#   make windows    cross-compile openfsd.exe with mingw-w64
#   make clean
#
# Works with GNU make 3.81+ and any C99 compiler (cc/gcc/clang/mingw).

CC      ?= cc
BUILD   ?= build
VERSION ?= $(shell git describe --tags --always --dirty 2>/dev/null || echo dev)

WARN    = -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion \
          -Wstrict-prototypes -Wmissing-prototypes -Wformat=2 -Wundef \
          -Wvla -Wcast-qual -Wwrite-strings
STD     = -std=c99
DEFS    = -D_POSIX_C_SOURCE=200809L -DOPENFSD_VERSION='"$(VERSION)"'
OPT     ?= -O2 -g
CFLAGS  ?=
WERROR  ?= -Werror
ALL_CFLAGS = $(STD) $(OPT) $(WARN) $(WERROR) $(DEFS) -Isrc $(CFLAGS)
LDFLAGS ?=
LDLIBS  ?= -lm -lpthread
BIN     ?= openfsd

# First-party library sources (everything except the process entry point).
LIB_SRC  = $(sort $(wildcard src/*/*.c src/*/*/*.c))
LIB_OBJ  = $(LIB_SRC:%.c=$(BUILD)/%.o)
MAIN_OBJ = $(BUILD)/src/main.o

TEST_SRC = $(sort $(wildcard tests/unit/*.c))
TEST_OBJ = $(TEST_SRC:%.c=$(BUILD)/%.o)

.PHONY: all test asan windows clean format-check hygiene

all: $(BIN)

$(BIN): $(MAIN_OBJ) $(LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/unit-tests: $(TEST_OBJ) $(LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

test: $(BUILD)/unit-tests
	./$(BUILD)/unit-tests

asan:
	$(MAKE) BUILD=build/asan OPT="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all" \
	        LDFLAGS="-fsanitize=address,undefined" test

windows:
	$(MAKE) BUILD=build/win CC=x86_64-w64-mingw32-gcc BIN=openfsd.exe \
	        LDLIBS="-lws2_32 -lbcrypt" openfsd.exe

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -MMD -MP -c -o $@ $<

hygiene:
	@! git ls-files | grep -E '\.(exe|dll)$$|^\.research/' || (echo "hygiene: binaries or .research tracked" && false)

clean:
	rm -rf $(BUILD) openfsd openfsd.exe

-include $(LIB_OBJ:.o=.d) $(MAIN_OBJ:.o=.d) $(TEST_OBJ:.o=.d)
