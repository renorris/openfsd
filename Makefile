# openfsd — single C99 binary.
#
#   make            build ./openfsd
#   make test       build and run unit tests
#   make asan       unit tests under AddressSanitizer + UBSan
#   make tsan       unit tests under ThreadSanitizer (worker pool, wakeups)
#   make poll       unit tests on the portable poll() event loop (what Windows runs)
#   make sim        Raft simulation sweep (SIM_SEEDS, SIM_STEPS, SIM_START)
#   make bench      ranging and broadcast benchmark (BENCH_ARGS="pilots controllers event%")
#   make build/loadtest   end-to-end load test over loopback (tests/bench/bench_load.c)
#   make build/bench_udp  v2 transport packets/s (tests/bench/bench_udp.c: mem|udp [conns] [seconds])
#   make windows    cross-compile openfsd.exe with mingw-w64
#   make motion-replay   build the v2 motion replay tool (tools/motion-replay.c)
#   make motion-check    replay the synthetic corpus and assert the motion acceptance rule
#   make motion-vectors  regenerate tests/fixtures/v2/motion/*.tsv (after a deliberate model change)
#   make fuzz       mutation-fuzz the parsers under ASan+UBSan (FUZZ_SECONDS, default 60)
#   make contract   run ./openfsd and check its HTTP API against docs/api/openapi.yaml
#                   (needs python3 with jsonschema and pyyaml)
#   make crash-test SIGKILL ./openfsd mid-write, restart, check the data and time to ready
#                   (python3, standard library only)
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
ALL_CFLAGS = $(STD) $(OPT) $(WARN) $(WERROR) $(DEFS) -Isrc -I$(BUILD)/gen -Ithird_party/sqlite -Ithird_party/monocypher $(CFLAGS)
LDFLAGS ?=
LDLIBS  ?= -lm -lpthread
BIN     ?= openfsd

# First-party library sources (everything except the process entry point).
LIB_SRC  = $(sort $(wildcard src/*/*.c src/*/*/*.c))
LIB_OBJ  = $(LIB_SRC:%.c=$(BUILD)/%.o)
MAIN_OBJ = $(BUILD)/src/main.o

# Vendored SQLite amalgamation: its own flags, never -Werror or our warnings.
# The database holds password hashes and the JWT secret, so SQLite creates it
# (and its -wal/-shm files, which copy its mode) owner-only on POSIX.
SQLITE_OBJ   = $(BUILD)/third_party/sqlite/sqlite3.o
SQLITE_FLAGS = -DSQLITE_THREADSAFE=1 -DSQLITE_DQS=0 -DSQLITE_DEFAULT_MEMSTATUS=0 \
               -DSQLITE_DEFAULT_FILE_PERMISSIONS=0600 \
               -DSQLITE_DEFAULT_WAL_SYNCHRONOUS=1 -DSQLITE_LIKE_DOESNT_MATCH_BLOBS \
               -DSQLITE_OMIT_DEPRECATED -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_OMIT_SHARED_CACHE \
               -DSQLITE_USE_ALLOCA
LIB_OBJ += $(SQLITE_OBJ)

# Vendored Monocypher (X25519, Ed25519, ChaCha20-Poly1305, BLAKE2b): also its
# own flags, no -Werror. Only src/crypto/aead.c includes its headers.
MONO_OBJ   = $(BUILD)/third_party/monocypher/monocypher.o \
             $(BUILD)/third_party/monocypher/optional/monocypher-ed25519.o
MONO_FLAGS = -std=c99 -Ithird_party/monocypher
LIB_OBJ += $(MONO_OBJ)

TEST_SRC = $(sort $(wildcard tests/unit/*.c))
TEST_OBJ = $(TEST_SRC:%.c=$(BUILD)/%.o)
# Deterministic Raft simulation (tests/sim/): a short run is part of the unit
# tests; `make sim` runs long sweeps.
SIM_OBJ  = $(BUILD)/tests/sim/sim.o $(BUILD)/tests/sim/lincheck.o

.PHONY: all test asan tsan poll bench sim windows clean format-check hygiene contract crash-test fuzz \
        motion-replay motion-check motion-vectors

all: $(BIN)

$(BIN): $(MAIN_OBJ) $(LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD)/unit-tests: $(TEST_OBJ) $(SIM_OBJ) $(LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

test: $(BUILD)/unit-tests
	./$(BUILD)/unit-tests

asan:
	$(MAKE) BUILD=build/asan OPT="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all" \
	        LDFLAGS="-fsanitize=address,undefined" test

tsan:
	$(MAKE) BUILD=build/tsan OPT="-O1 -g -fno-omit-frame-pointer -fsanitize=thread" \
	        LDFLAGS="-fsanitize=thread" test

# Linux and macOS/BSD use epoll and kqueue; this runs the suite on the
# fallback loop that other systems (and Windows, through WSAPoll) get.
poll:
	$(MAKE) BUILD=build/poll CFLAGS="$(CFLAGS) -DOPENFSD_LOOP_POLL" test

SIM_SEEDS ?= 1000
SIM_STEPS ?= 20000
SIM_START ?= 1

$(BUILD)/sim: $(BUILD)/tests/sim/main.o $(SIM_OBJ) $(LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

sim: $(BUILD)/sim
	./$(BUILD)/sim -s $(SIM_START) -n $(SIM_SEEDS) -t $(SIM_STEPS)

BENCH_ARGS ?= 5000 600 20
BENCH_OBJ   = $(BUILD)/tests/bench/bench_registry.o

$(BUILD)/bench: $(BENCH_OBJ) $(LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

bench: $(BUILD)/bench
	./$(BUILD)/bench $(BENCH_ARGS)

# v2 transport packets/s, in memory or over loopback: see tests/bench/bench_udp.c.
UDPB_OBJ = $(BUILD)/tests/bench/bench_udp.o

$(BUILD)/bench_udp: $(UDPB_OBJ) $(LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# End-to-end load test over loopback: see tests/bench/bench_load.c.
LOAD_OBJ = $(BUILD)/tests/bench/bench_load.o

$(BUILD)/loadtest: $(LOAD_OBJ) $(LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# v2 motion contract: synthetic corpus replay (tools/motion-replay.c).
MR_OBJ = $(BUILD)/tools/motion-replay.o $(filter $(BUILD)/src/core/% $(BUILD)/src/v2/motion.o $(BUILD)/src/v2/filter.o \
         $(BUILD)/src/v2/state.o,$(LIB_OBJ))

$(BUILD)/motion-replay: $(MR_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

motion-replay: $(BUILD)/motion-replay

motion-check: $(BUILD)/motion-replay
	./$(BUILD)/motion-replay --check

motion-vectors: $(BUILD)/motion-replay
	./$(BUILD)/motion-replay --vectors tests/fixtures/v2/motion

windows:
	$(MAKE) BUILD=build/win CC=x86_64-w64-mingw32-gcc BIN=openfsd.exe \
	        LDLIBS="-lws2_32 -lbcrypt -ladvapi32" openfsd.exe

FUZZ_SECONDS ?= 60
FUZZ_OBJ = $(BUILD)/tests/fuzz/fuzz.o \
           $(filter-out $(BUILD)/src/transport/driver.o, \
             $(filter $(BUILD)/src/core/% $(BUILD)/src/proto/% $(BUILD)/src/crypto/% \
                      $(BUILD)/src/v2/% $(BUILD)/src/transport/% \
                      $(BUILD)/src/cluster/raft_wire.o,$(LIB_OBJ))) $(MONO_OBJ)

$(BUILD)/fuzz: $(FUZZ_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

fuzz:
	$(MAKE) BUILD=build/fuzz OPT="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all" \
	        LDFLAGS="-fsanitize=address,undefined" build/fuzz/fuzz
	./build/fuzz/fuzz -t $(FUZZ_SECONDS) -o build/fuzz $(wildcard tests/fixtures/packets/*.tsv) \
	    $(wildcard tests/fixtures/v2/messages/*.txt) $(wildcard tests/fixtures/v2/state/*.tsv)

# Web assets (src/web/static/) are compiled in by a small host tool. HOST_CC
# stays the native compiler when CC is a cross compiler.
HOST_CC   ?= cc
EMBED     = $(BUILD)/tools/embed
ASSETS    = src/web/static/app.css src/web/static/live.js
ASSETS_H  = $(BUILD)/gen/web_assets.h

$(EMBED): tools/embed.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c99 -O2 -o $@ $<

$(ASSETS_H): $(EMBED) $(ASSETS)
	@mkdir -p $(dir $@)
	$(EMBED) $@ APP_CSS=src/web/static/app.css LIVE_JS=src/web/static/live.js

$(BUILD)/src/web/assets.o: $(ASSETS_H)

$(SQLITE_OBJ): third_party/sqlite/sqlite3.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(SQLITE_FLAGS) $(CFLAGS) -w -c -o $@ $<

$(BUILD)/third_party/monocypher/%.o: third_party/monocypher/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(MONO_FLAGS) $(CFLAGS) -w -c -o $@ $<

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -MMD -MP -c -o $@ $<

contract: $(BIN)
	python3 tests/contract/openapi_check.py ./$(BIN)

crash-test: $(BIN)
	python3 tests/crash/crash_restart.py ./$(BIN)

hygiene:
	@! git ls-files | grep -E '\.(exe|dll|db|db-wal|db-shm|db-journal|sqlite3?|pem|key|p12)$$|^\.research/|^docs/(design|research|security)/|(^|/)\.env(\..*)?$$' || \
	    (echo "hygiene: binaries, databases, secrets, .research or private docs tracked" && false)
	@! grep -nE '\b(strcpy|strcat|sprintf|vsprintf|gets|atoi|atol|strtok)\s*\(' $(LIB_SRC) src/main.c || \
	    (echo "hygiene: banned libc call (see AGENTS.md)" && false)

clean:
	rm -rf $(BUILD) openfsd openfsd.exe

-include $(filter-out $(SQLITE_OBJ:.o=.d) $(MONO_OBJ:.o=.d),$(LIB_OBJ:.o=.d)) $(MAIN_OBJ:.o=.d) $(TEST_OBJ:.o=.d) $(BENCH_OBJ:.o=.d) $(LOAD_OBJ:.o=.d) $(UDPB_OBJ:.o=.d) \
         $(SIM_OBJ:.o=.d) $(BUILD)/tests/sim/main.d $(BUILD)/tools/motion-replay.d
