# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

# openfsd — single C99 binary.
#
#   make            build ./openfsd
#   make test       build and run unit tests; make -j8 test: eight compilers, then eight suites at a time
#   make asan       unit tests under AddressSanitizer + UBSan
#   make tsan       unit tests under ThreadSanitizer (worker pool, wakeups)
#   make poll       unit tests on the portable poll() event loop (what Windows runs)
#   make sim        Raft simulation sweep (SIM_SEEDS, SIM_STEPS, SIM_START; SIM_STORE=1 runs the
#                   replicated SQLite state machine instead of the key-value model)
#   make bench      ranging and broadcast benchmark (BENCH_ARGS="pilots controllers event%")
#   make build/loadtest   end-to-end load test over loopback (tests/bench/bench_load.c)
#   make build/bench_udp  v2 transport packets/s (tests/bench/bench_udp.c: mem|udp [conns] [seconds],
#                         or server/client on two machines)
#   make build/bench_radio build/bench_router build/bench_seal   speed of voice's parts
#   make bench-v2load     v2 server load test: build/bench_v2load serve | load LINK (tests/bench/bench_v2load.c)
#   make build/aptdat-check  every airport of an X-Plane apt.dat through the converter (tests/bench/aptdat-check.c)
#   make build/aptpack-check a pack of airports against the apt.dat it was made from (tests/bench/aptpack-check.c)
#   make build/p2p_nat    peer-to-peer NAT drill (tests/bench/p2p_nat.c; run by tests/bench/p2p_nat.sh)
#   make build/store-writer   write loop and verifier for storage failover drills (tests/store/)
#   make build/cluster-driver writes, outage timing and verifier for cluster drills (tests/cluster/)
#   make sim-roles  long seeded simulation of every role (tests/unit/test_roles.c: ROLES_SIM_SEEDS,
#                   default 200, ROLES_SIM_SECONDS 60, ROLES_SIM_FIRST 1)
#   make roles-probe  build/roles-probe, the client side of the role drills (tests/roles/)
#   make windows    cross-compile openfsd.exe with mingw-w64
#   make client     the GUI client ./openfsd-client (docs/client.md; macOS, Linux/BSD with X11)
#   make client-windows  openfsd-client.exe with mingw-w64
#   make client-macos    the client for macOS, built on Linux (tools/macos/build.sh)
#   make macos-check     on a Mac: what client-macos is built with against Apple's SDK
#   make gui-demo   build/gui-demo: a loopback v2 server with simulated traffic for the client
#   make adapter-lib  the adapter library (src/adapter/adapter.h): static + shared for this host
#   make adapter-windows  build/adapter-win32/ (x86) and build/adapter-win64/ (x64):
#                   openfsd_adapter.dll and its import library libopenfsd_adapter.dll.a
#   make adapter-probe  build/adapter-probe: another pilot or controller, scripted on the adapter
#                   library (tests/adapter/probe.c); make adapter-probe-windows: the .exe
#   make adapters-native  the generic part of the native client adapters (adapters/native/) for Windows
#                   x86 and x64: build/adapters-native/ARCH/. adapters/native/build.sh makes an adapter of it
#   make motion-replay   build the v2 motion replay tool (tools/motion-replay.c)
#   make motion-check    replay the synthetic corpus and assert the motion acceptance rule
#   make motion-vectors  regenerate tests/fixtures/v2/motion/*.tsv (after a deliberate model change)
#   make fuzz       mutation-fuzz the parsers under ASan+UBSan (FUZZ_SECONDS, default 60)
#   make contract   run ./openfsd and check its HTTP API against docs/api/openapi.yaml
#                   (needs python3 with jsonschema and pyyaml; CONTRACT_DB=URL runs it on PostgreSQL)
#   make web-check  the overview page's script against a stand-in for the page and the stream (node)
#   make handoff-check a server moves to another place under load, and either one is killed
#   make quiet-check a server restarts, or moves, and the programs of the people online tell them nothing
#   make crash-test SIGKILL ./openfsd mid-write, restart, check the data and time to ready
#                   (python3, standard library only)
#   make idle-check  ./openfsd with nobody on it: no wakeups, no processor time, and awake at once for whoever
#                   comes (python3, standard library only; about half a minute)
#   make dns-check  deploy/dns/route53 against a stand-in for AWS, and servers whose name follows them
#                   (bash, curl, jq and python3, standard library only; about a minute)
#   make sweatbox-check  the sweatbox over loopback: ./openfsd, an instructor on the adapter library and a
#                   student on a plaintext client, a restart, 200 aircraft (python3, standard library only)
#   make text       after a change to [ctl...] in locale/en.toml: its texts into install.sh (locale/README.md)
#   make text-check locale/ against the code: every text used, none written in the code
#   make clean
#
#   PG=1            add the PostgreSQL-wire storage backend (links libpq, found with pg_config,
#                   or set PG_CONFIG, PG_CFLAGS, PG_LIBS). Objects go to build/pg; the default
#                   build needs nothing beyond libc. OPENFSD_TEST_PG=conninfo runs the store and
#                   web tests on that database too (docs/storage.md).
#   PSEUDO=1        with a made-up language, en-XA, to look for text that is not from locale/ (use a
#                   BUILD of its own)
#
# Works with GNU make 3.81+ and any C99 compiler (cc/gcc/clang/mingw).

CC      ?= cc
PG      ?=
ifeq ($(PG),1)
BUILD   ?= build/pg
else
BUILD   ?= build
endif
VERSION ?= $(shell git describe --tags --always --dirty 2>/dev/null || echo dev)

WARN    = -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion \
          -Wstrict-prototypes -Wmissing-prototypes -Wformat=2 -Wundef \
          -Wvla -Wcast-qual -Wwrite-strings
STD     = -std=c99
DEFS    = -D_POSIX_C_SOURCE=200809L -DOPENFSD_VERSION='"$(VERSION)"'
OPT     ?= -O2 -g
CFLAGS  ?=
WERROR  ?= -Werror
# No path of the computer that builds in what it builds (debug information and
# __FILE__ have them): the checkout becomes ".". Twice, because a shell may have
# come here through a link. Compilers that do not know the option go without,
# and so does a checkout with a blank in its path.
PATH_MAP := $(if $(word 2,x$(CURDIR)x$(PWD)x),,$(shell $(CC) -Werror -ffile-prefix-map=a=b -E -x c /dev/null >/dev/null 2>&1 && \
              echo '-ffile-prefix-map=$(CURDIR)=. -ffile-prefix-map=$(or $(PWD),/nowhere)=.'))
# GCC for Windows x64 keeps the stack aligned to 16 bytes and still saves 32-byte
# AVX registers there with moves that need 32: an access violation, or not,
# depending on where the stack lies. The assembler (binutils 2.38) writes moves
# that need no alignment instead, which cost the same. An older one: no vectors.
# tools/win64-vectors.sh looks at the result.
WIN64_ASM := $(if $(findstring x86_64-w64-mingw32,$(shell $(CC) -dumpmachine 2>/dev/null)),$(shell \
               $(CC) -Wa,-muse-unaligned-vector-move -c -o /dev/null -x c /dev/null >/dev/null 2>&1 && \
               echo '-Wa,-muse-unaligned-vector-move' || echo '-DOPENFSD_NO_SIMD'))
ALL_CFLAGS = $(STD) $(OPT) $(PATH_MAP) $(WIN64_ASM) $(WARN) $(WERROR) $(DEFS) -Isrc -I$(BUILD)/gen -Ithird_party/sqlite -Ithird_party/monocypher $(CFLAGS)
LDFLAGS ?=
LDLIBS  ?= -lm -lpthread
BIN     ?= openfsd

# First-party library sources (everything except the process entry point).
# src/gui/ is the GUI client's (make client): never in the server binary.
# Nor are src/voice/ and src/audio/ (VOICE_LIB_OBJ, below): the server only
# forwards voice and has no codec.
LIB_SRC  = $(filter-out src/gui/% src/voice/% src/audio/%,$(sort $(wildcard src/*/*.c src/*/*/*.c)))
# The GUI client's headless half (view model, settings, session, PNG): pure
# or socket code only, so the unit tests link it; the window half is below.
GUI_CORE_SRC = src/gui/model.c src/gui/geo.c src/gui/geo_data.c src/gui/png.c src/gui/session.c src/gui/settings.c \
               src/gui/mapstat.c src/gui/lang.c src/gui/scope.c
# updates, the pure half: version order, release choice, the signed manifest
GUI_CORE_SRC += src/gui/update.c src/gui/unzip.c
# the user's clients, the pure half: where each is, its row's words, requests from outside
GUI_CORE_SRC += src/gui/adapters.c src/gui/clistat.c src/gui/request.c
# input between two frames, in order
GUI_CORE_SRC += src/gui/input.c
# voice settings, sound devices and their tests: what links the core files links VOICE_LIB_OBJ too
GUI_CORE_SRC += src/gui/voiceset.c
# the sweatbox window, the pure half: its map's geometry, file names
GUI_CORE_SRC += src/gui/sbxview.c src/gui/filelist.c src/gui/sbxctl.c src/gui/sbxact.c src/gui/sbxadd.c src/gui/sbxplace.c src/gui/sbxdots.c src/gui/sbxroute.c src/gui/sbxpose.c
# the sweatbox terminal, the pure half: its words and lines, the line being typed
GUI_CORE_SRC += src/gui/sbxterm.c src/gui/lineedit.c
# its editors without their screens
GUI_CORE_SRC += src/gui/aptedit.c src/gui/airedit.c src/gui/airgen.c
# its navigation, without a window
GUI_CORE_SRC += src/gui/sbxnav.c src/gui/sbxtry.c src/gui/sbxfiled.c src/gui/sbxclear.c
GUI_CORE_OBJ = $(GUI_CORE_SRC:%.c=$(BUILD)/%.o) $(call text_obj,gui)
# The native client adapters' pure files (below): in the unit tests of every platform.
NATIVE_PURE_OBJ = $(BUILD)/adapters/native/scan.o $(BUILD)/adapters/native/wire.o $(BUILD)/adapters/native/layout.o \
                  $(BUILD)/adapters/native/sweatbox_view.o $(BUILD)/adapters/coreclr/il.o $(call text_obj,adapters)

UNAME_S := $(shell uname -s)

# DNS records (src/net/srv.c): part of the C library, but not in glibc before 2.34. musl has an empty one.
# Not when this Linux builds for Windows or macOS (the client's build says GUI_OS, an adapter's UNAME_S).
ifeq ($(UNAME_S),Linux)
ifeq ($(findstring mingw,$(CC))$(filter macos,$(GUI_OS)),)
LDLIBS += -lresolv
endif
endif

# AF_XDP fast path for v2 UDP sockets (src/net/xdp.c): only with XDP=1, Linux, libxdp + libbpf.
ifeq ($(XDP),1)
ifneq ($(shell uname -s),Linux)
$(error XDP=1 needs Linux (AF_XDP))
endif
DEFS   += -DOPENFSD_XDP
LDLIBS += -lxdp -lbpf
endif

# PostgreSQL-wire backend (src/store/pg.c): only with PG=1.
ifeq ($(PG),1)
PG_CONFIG ?= pg_config
PG_CFLAGS ?= -I$(shell $(PG_CONFIG) --includedir)
PG_LIBS   ?= -L$(shell $(PG_CONFIG) --libdir) -lpq
DEFS     += -DOPENFSD_PG
LDLIBS   += $(PG_LIBS)
$(BUILD)/src/store/pg.o: ALL_CFLAGS += $(PG_CFLAGS)
else
LIB_SRC  := $(filter-out src/store/pg.c,$(LIB_SRC))
endif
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

# Voice: the engine (src/voice/) and sound devices (src/audio/) with vendored
# Opus and miniaudio, for the adapter library, the GUI client and the unit
# tests. Never in the server: LIB_SRC leaves them out.
VOICE_SRC = $(filter-out src/audio/ma_impl.c,$(sort $(wildcard src/voice/*.c src/audio/*.c)))
VOICE_OBJ = $(VOICE_SRC:%.c=$(BUILD)/%.o)
# Opus (third_party/opus/README.md): floating point, plain C, own flags, no
# -Werror. Hidden: neither our libraries nor the macOS program export it.
OPUS_OBJ   = $(patsubst %.c,$(BUILD)/%.o,$(wildcard third_party/opus/celt/*.c third_party/opus/silk/*.c \
               third_party/opus/silk/float/*.c third_party/opus/src/*.c))
OPUS_FLAGS = -std=c99 -fvisibility=hidden -DOPUS_BUILD -DOPUS_EXPORT= -DVAR_ARRAYS -DHAVE_LRINTF -DHAVE_LRINT \
             -DPACKAGE_VERSION='"1.6.1"' -Ithird_party/opus/include -Ithird_party/opus/celt \
             -Ithird_party/opus/silk -Ithird_party/opus/silk/float -Ithird_party/opus
# miniaudio (third_party/miniaudio/README.md), as src/audio/ma.h configures it.
# It opens the system's sound libraries at run time: nothing to link, except
# that before glibc 2.34 Linux has dlopen in a library of its own.
MA_OBJ     = $(BUILD)/src/audio/ma_impl.o
VOICE_LIBS := $(if $(findstring linux,$(shell $(CC) -dumpmachine 2>/dev/null)),-ldl)
VOICE_LIB_OBJ = $(VOICE_OBJ) $(OPUS_OBJ) $(MA_OBJ) $(call text_obj,voice)
$(VOICE_OBJ) $(BUILD)/tests/unit/test_codec.o: ALL_CFLAGS += -isystem third_party/opus/include -isystem third_party/miniaudio
# The words people read: locale/ (its README), made into C by tools/text.c, one file for each component (the first
# part of a section's name). PSEUDO=1 adds a made-up language, en-XA, to find text that is not from there.
PSEUDO     ?=
LOCALE_EN   = locale/en.toml
LOCALE_MORE = $(filter-out locale/en.toml,$(sort $(wildcard locale/*.toml)))
TEXT_ARGS   = --lang en $(LOCALE_EN) $(foreach f,$(LOCALE_MORE),--lang $(basename $(notdir $(f))) $(f)) $(if $(filter 1,$(PSEUDO)),--pseudo)
TEXT_TOOL   = $(BUILD)/tools/text
TEXT_STAMP  = $(BUILD)/gen/text/stamp
TEXT_COMPS := $(shell sed -n 's/^\[\([a-z0-9_]*\)[].].*/\1/p' $(LOCALE_EN) | sort -u)
text_obj    = $(patsubst %,$(BUILD)/gen/text/%.o,$(filter $(TEXT_COMPS),$(1)))
TEXT_BOTH   = $(BUILD)/gen/text/langs.o $(call text_obj,common client sweatbox)
LIB_OBJ    += $(TEXT_BOTH) $(call text_obj,server web adapter)

TEST_SRC = $(sort $(wildcard tests/unit/*.c))
TEST_OBJ = $(TEST_SRC:%.c=$(BUILD)/%.o)
# Deterministic Raft simulation (tests/sim/): a short run is part of the unit
# tests; `make sim` runs long sweeps.
SIM_OBJ  = $(BUILD)/tests/sim/sim.o $(BUILD)/tests/sim/lincheck.o

.PHONY: client-macos macos-check FORCE all test sbx-check sbx-asan manual-pictures sweatbox-check asan tsan poll bench bench-v2load sim sim-roles roles-probe windows clean format-check hygiene hooks contract schemas-check crash-test handoff-check quiet-check idle-check dns-check fuzz \
        client client-windows gui-demo clients-check adapters-check pixelformat-check web-check \
        clients-check-input clients-check-live clients-check-cli clients-check-launcher \
        adapter-lib adapter-windows adapter-probe adapter-probe-windows \
        adapters-native adapters-native-x86 adapters-native-x64 native-parts \
        adapters-native-stub-x86 adapters-native-stub-x64 coreclr-parts \
        motion-replay motion-check motion-vectors dist ctl-check text text-check

all: $(BIN)

# ./openfsd is shared by the default and PG=1 builds: relink when the
# variant changes, even if the other variant's objects are older.
VARIANT = $(BUILD)/variant.stamp
$(VARIANT): FORCE
	@mkdir -p $(dir $@)
	@echo '$(BIN) $(PG)' | cmp -s - $@ || echo '$(BIN) $(PG)' > $@
	@for f in build/*variant.stamp build/*/variant.stamp; do [ "$$f" = "$@" ] || rm -f "$$f"; done

# The adapter library is for client programs and needs the voice libraries: neither
# the server nor the tools and benchmarks beside it have it.
SRV_OBJ = $(filter-out $(BUILD)/src/adapter/% $(BUILD)/gen/text/adapter.o,$(LIB_OBJ))
$(BIN): $(MAIN_OBJ) $(SRV_OBJ) $(VARIANT)
	$(CC) $(LDFLAGS) -o $@ $(filter %.o,$^) $(LDLIBS)

$(BUILD)/unit-tests: $(TEST_OBJ) $(SIM_OBJ) $(GUI_CORE_OBJ) $(NATIVE_PURE_OBJ) $(LIB_OBJ) $(VOICE_LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(VOICE_LIBS) $(LDLIBS)

# Every suite is a target, run in a process of its own: `make -j4 test` compiles
# and tests four at a time. Those that take longest begin first, or the last one
# would run alone at the end; most of their time is waiting, not work. A suite
# that fails lets the others run, and `test` fails at the end (tests/unit/run.sh).
SUITES := $(shell sed -n 's/^ *X(\([a-z0-9_]*\)).*/\1/p' tests/unit/suites.h 2>/dev/null)
SUITES_SLOW = v2srv v2srv_fsd adapter_voice sbx_chat sbx_crowd sbx_words1 sbx_words2 sbx_words3 cluster fsd_flush raft_sim web adapter udp http metar voice router sbx_fly
RUN_SUITES = $(patsubst %,suite-%,$(filter $(SUITES),$(SUITES_SLOW)) $(filter-out $(SUITES_SLOW),$(SUITES)))
.PHONY: suites-start $(RUN_SUITES)

suites-start: $(BUILD)/unit-tests
	@sh tests/unit/run.sh $(BUILD) start

$(RUN_SUITES): suite-%: suites-start
	@sh tests/unit/run.sh $(BUILD) suite $*

test: $(RUN_SUITES)
	@sh tests/unit/run.sh $(BUILD) total

asan:
	$(MAKE) BUILD=$(BUILD)/asan OPT="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all" \
	        LDFLAGS="-fsanitize=address,undefined" test

tsan:
	$(MAKE) BUILD=$(BUILD)/tsan OPT="-O1 -g -fno-omit-frame-pointer -fsanitize=thread" \
	        LDFLAGS="-fsanitize=thread" test

# Linux and macOS/BSD use epoll and kqueue; this runs the suite on the
# fallback loop that other systems (and Windows, through WSAPoll) get.
poll:
	$(MAKE) BUILD=$(BUILD)/poll CFLAGS="$(CFLAGS) -DOPENFSD_LOOP_POLL" test

SIM_SEEDS ?= 1000
SIM_STEPS ?= 20000
SIM_START ?= 1

# Seeded simulation of all roles (core, edges, relay) with drops, delays,
# partitions, crashes and restarts; a short run is part of the unit tests.
ROLES_SIM_SEEDS ?= 200
ROLES_SIM_SECONDS ?= 60
ROLES_SIM_FIRST ?= 1
sim-roles: $(BUILD)/unit-tests
	ROLES_TEST=sim ROLES_SIM_SEEDS=$(ROLES_SIM_SEEDS) ROLES_SIM_SECONDS=$(ROLES_SIM_SECONDS) \
	ROLES_SIM_FIRST=$(ROLES_SIM_FIRST) ROLES_VERBOSE=$(ROLES_VERBOSE) ./$(BUILD)/unit-tests roles

# The client side of the role drills (tests/roles/drill.sh).
$(BUILD)/roles-probe: $(BUILD)/tests/roles/probe.o $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

roles-probe: $(BUILD)/roles-probe

$(BUILD)/sim: $(BUILD)/tests/sim/main.o $(SIM_OBJ) $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

sim: $(BUILD)/sim
	./$(BUILD)/sim -s $(SIM_START) -n $(SIM_SEEDS) -t $(SIM_STEPS) $(if $(filter 1,$(SIM_STORE)),-S)

BENCH_ARGS ?= 5000 600 20
BENCH_OBJ   = $(BUILD)/tests/bench/bench_registry.o

$(BUILD)/bench: $(BENCH_OBJ) $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

bench: $(BUILD)/bench
	./$(BUILD)/bench $(BENCH_ARGS)

# v2 transport packets/s, in memory or over loopback: see tests/bench/bench_udp.c.
UDPB_OBJ = $(BUILD)/tests/bench/bench_udp.o

$(BUILD)/bench_udp: $(UDPB_OBJ) $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# v2 load test: simulated v2 clients and a bench server (tests/bench/bench_v2load.c).
V2LOAD_OBJ = $(BUILD)/tests/bench/bench_v2load.o

$(BUILD)/bench_v2load: $(V2LOAD_OBJ) $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

bench-v2load: $(BUILD)/bench_v2load

# Voice: signal paths, who hears whom, encryption for many listeners (the head of each says what it takes).
VOICEB = bench_radio bench_router bench_seal
VOICEB_OBJ = $(VOICEB:%=$(BUILD)/tests/bench/%.o)
$(VOICEB_OBJ): ALL_CFLAGS += -Itests/bench
$(VOICEB:%=$(BUILD)/%): $(BUILD)/%: $(BUILD)/tests/bench/%.o $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# The airports of an apt.dat of one's own, converted and checked: see tests/bench/aptdat-check.c. And the server's pack of
# them against that file: aptpack-check.c.
APTDAT_OBJ = $(BUILD)/tests/bench/aptdat-check.o $(BUILD)/tests/bench/aptpack-check.o

$(BUILD)/aptdat-check $(BUILD)/aptpack-check: $(BUILD)/%: $(BUILD)/tests/bench/%.o $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# Peer-to-peer NAT drill: a server and single peers on real sockets (tests/bench/p2p_nat.c, p2p_nat.sh).
P2PNAT_OBJ = $(BUILD)/tests/bench/p2p_nat.o

$(BUILD)/p2p_nat: $(P2PNAT_OBJ) $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# End-to-end load test over loopback: see tests/bench/bench_load.c.
LOAD_OBJ = $(BUILD)/tests/bench/bench_load.o

$(BUILD)/loadtest: $(LOAD_OBJ) $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# v2 motion contract: synthetic corpus replay (tools/motion-replay.c).
MR_OBJ = $(BUILD)/tools/motion-replay.o $(BUILD)/gen/text/langs.o $(filter $(BUILD)/src/core/% $(BUILD)/src/v2/motion.o $(BUILD)/src/v2/filter.o \
         $(BUILD)/src/v2/state.o,$(LIB_OBJ))

$(BUILD)/motion-replay: $(MR_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

motion-replay: $(BUILD)/motion-replay

# The GUI client's signed release manifests (tools/release-sign.c; the release workflow).
RS_OBJ = $(BUILD)/tools/release-sign.o $(filter $(BUILD)/src/core/slice.o $(BUILD)/src/crypto/%,$(LIB_OBJ)) $(MONO_OBJ)

$(BUILD)/release-sign: $(RS_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

motion-check: $(BUILD)/motion-replay
	./$(BUILD)/motion-replay --check

motion-vectors: $(BUILD)/motion-replay
	./$(BUILD)/motion-replay --vectors tests/fixtures/v2/motion

# Storage drills (tests/store/): build with PG=1 for PostgreSQL and YugabyteDB.
WRITER_OBJ = $(BUILD)/tests/store/store_writer.o

$(BUILD)/store-writer: $(WRITER_OBJ) $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# Cluster drills (tests/cluster/drill.sh).
CDRV_OBJ = $(BUILD)/tests/cluster/driver.o

$(BUILD)/cluster-driver: $(CDRV_OBJ) $(SRV_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

windows:
	$(MAKE) BUILD=build/win CC=x86_64-w64-mingw32-gcc BIN=openfsd.exe \
	        LDLIBS="-lws2_32 -lbcrypt -ladvapi32 -liphlpapi -ldnsapi" openfsd.exe
	tools/win64-vectors.sh x86_64-w64-mingw32-objdump openfsd.exe

# What a v2 client is made of: the client core and what it stands on, without
# the server. The adapter library and the GUI client link it.
CLIENT_LIB_OBJ = $(filter $(BUILD)/src/client/% $(BUILD)/src/transport/% $(BUILD)/src/v2/% \
                          $(BUILD)/src/sweatbox/% $(BUILD)/src/crypto/% $(BUILD)/src/core/% $(BUILD)/src/proto/% $(BUILD)/src/app/keys.o \
                          $(BUILD)/src/net/loop%.o $(BUILD)/src/net/clock.o $(BUILD)/src/net/vdso.o $(BUILD)/src/net/sock.o $(BUILD)/src/net/udp.o \
                          $(BUILD)/src/net/srv.o $(BUILD)/src/net/netif.o $(BUILD)/src/net/portmap.o $(BUILD)/src/net/portmap_wire.o \
                          $(BUILD)/src/net/xdp.o $(BUILD)/src/net/fs.o $(BUILD)/src/net/fjpool.o $(BUILD)/src/net/workers.o,$(LIB_OBJ)) $(MONO_OBJ) $(TEXT_BOTH)

# The adapter library (src/adapter/adapter.h, docs/adapters.md). Only the oa_*
# functions are exported from the shared library. The Windows DLLs need
# nothing that Windows does not have (no mingw runtime DLLs).
ADAPTER_LIB_OBJ = $(filter $(BUILD)/src/adapter/% $(BUILD)/gen/text/adapter.o $(BUILD)/src/sweatbox/cmd.o $(BUILD)/src/sweatbox/phrase.o,$(LIB_OBJ)) \
                  $(filter-out $(BUILD)/src/sweatbox/% $(BUILD)/src/proto/% $(BUILD)/src/v2/fsd%,$(CLIENT_LIB_OBJ)) $(VOICE_LIB_OBJ)
ADAPTER_CFLAGS = $(CFLAGS) -fvisibility=hidden -DOA_BUILD_DLL
ADAPTER_LIBS ?= -lm -lpthread $(filter -lresolv,$(LDLIBS))
ADAPTER_WIN_LIBS = -lws2_32 -lbcrypt -ladvapi32 -liphlpapi -ldnsapi
ifeq ($(UNAME_S),Darwin)
ADAPTER_SHARED = libopenfsd_adapter.dylib
ADAPTER_SHARED_FLAGS = -dynamiclib -install_name @rpath/libopenfsd_adapter.dylib
else
ADAPTER_SHARED = libopenfsd_adapter.so
ADAPTER_SHARED_FLAGS = -shared -Wl,-soname,libopenfsd_adapter.so.1
endif

$(BUILD)/libopenfsd_adapter.a: $(ADAPTER_LIB_OBJ)
	rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/$(ADAPTER_SHARED): $(ADAPTER_LIB_OBJ)
	$(CC) $(LDFLAGS) $(ADAPTER_SHARED_FLAGS) -o $@ $^ $(VOICE_LIBS) $(ADAPTER_LIBS)

# What packages get has no symbols; symbols/ keeps the same file with them, for crash dumps.
$(BUILD)/openfsd_adapter.dll: $(ADAPTER_LIB_OBJ)
	@mkdir -p $(BUILD)/symbols
	$(CC) $(LDFLAGS) -shared -static-libgcc -o $(BUILD)/symbols/$(@F) $^ -Wl,--out-implib,$(BUILD)/libopenfsd_adapter.dll.a $(ADAPTER_WIN_LIBS)
	$(CC:gcc=objcopy) --strip-all --long-section-names=disable $(BUILD)/symbols/$(@F) $@

$(BUILD)/adapter-probe $(BUILD)/adapter-probe.exe: $(BUILD)/tests/adapter/probe.o $(ADAPTER_LIB_OBJ)
	$(CC) $(LDFLAGS) $(ADAPTER_PROBE_FLAGS) -o $@ $^ $(VOICE_LIBS) $(ADAPTER_LIBS)

adapter-lib:
	$(MAKE) BUILD=build/adapter CFLAGS="$(ADAPTER_CFLAGS) -fPIC" \
	        build/adapter/libopenfsd_adapter.a build/adapter/$(ADAPTER_SHARED)

# x86: a client's threads may call with the FPU set to single precision and a
# stack aligned to 4 bytes only, so no x87 arithmetic and realigned entries.
ADAPTER_X86_FLAGS = -msse2 -mfpmath=sse -mstackrealign

adapter-windows:
	$(MAKE) BUILD=build/adapter-win32 CC=i686-w64-mingw32-gcc CFLAGS="$(ADAPTER_CFLAGS) $(ADAPTER_X86_FLAGS)" \
	        build/adapter-win32/openfsd_adapter.dll
	$(MAKE) BUILD=build/adapter-win64 CC=x86_64-w64-mingw32-gcc CFLAGS="$(ADAPTER_CFLAGS)" \
	        build/adapter-win64/openfsd_adapter.dll
	tools/win64-vectors.sh x86_64-w64-mingw32-objdump build/adapter-win64/openfsd_adapter.dll

adapter-probe: $(BUILD)/adapter-probe

adapter-probe-windows:
	$(MAKE) BUILD=build/adapter-win64 CC=x86_64-w64-mingw32-gcc CFLAGS="$(ADAPTER_CFLAGS)" \
	        ADAPTER_LIBS="$(ADAPTER_WIN_LIBS)" ADAPTER_PROBE_FLAGS=-static-libgcc build/adapter-win64/adapter-probe.exe

# The native client adapters (adapters/native/, docs/adapters.md): what is
# generic, for Windows x86 and x64. libhost.a goes into an adapter's DLL,
# launch.o and liblaunch.a into its launcher; adapters/native/build.sh links
# them with a client's own part. scan.c, wire.c, layout.c and sweatbox_view.c are pure
# and in the unit tests (NATIVE_PURE_OBJ, above).
NATIVE_CORE   = $(BUILD)/src/core/buf.o $(BUILD)/src/core/slice.o $(BUILD)/src/core/json.o $(BUILD)/src/core/thread.o \
                $(BUILD)/src/core/text.o \
                $(BUILD)/gen/text/langs.o $(call text_obj,adapters)
# the texts of each client's own part: build.sh links the one of its client
NATIVE_TEXT   = $(call text_obj,euroscope vrc swift xpilot)
NATIVE_COMMON = $(BUILD)/adapters/native/wire.o $(BUILD)/adapters/native/winutil.o
NATIVE_HOST   = $(NATIVE_COMMON) $(BUILD)/adapters/native/host.o $(BUILD)/adapters/native/guard.o \
                $(BUILD)/adapters/native/hook.o $(BUILD)/adapters/native/gate.o $(BUILD)/adapters/native/scan.o \
                $(BUILD)/adapters/native/ui.o $(BUILD)/adapters/native/layout.o \
                $(BUILD)/adapters/native/sweatbox.o $(BUILD)/adapters/native/sweatbox_win.o \
                $(BUILD)/adapters/native/sweatbox_file.o $(BUILD)/adapters/native/sweatbox_view.o
NATIVE_LAUNCH = $(NATIVE_COMMON) $(BUILD)/adapters/native/find.o $(BUILD)/adapters/native/inject.o
NATIVE_OBJ    = $(sort $(NATIVE_HOST) $(NATIVE_LAUNCH) $(BUILD)/adapters/native/launch.o)
$(sort $(NATIVE_OBJ) $(NATIVE_PURE_OBJ)): ALL_CFLAGS += -Iadapters/native -isystem third_party/minhook/include

# Vendored MinHook: its own flags, no -Werror.
MINHOOK_OBJ = $(patsubst %.c,$(BUILD)/%.o,$(wildcard third_party/minhook/src/*.c third_party/minhook/src/hde/*.c))
$(BUILD)/third_party/minhook/%.o: third_party/minhook/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(PATH_MAP) $(WIN64_ASM) $(CFLAGS) -w -c -o $@ $<

$(BUILD)/libhost.a: $(NATIVE_HOST) $(NATIVE_CORE) $(MINHOOK_OBJ)
	@rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/liblaunch.a: $(NATIVE_LAUNCH) $(NATIVE_CORE) $(BUILD)/src/crypto/sha256.o $(BUILD)/src/crypto/encode.o
	@rm -f $@
	$(AR) rcs $@ $^

# The adapters for .NET clients on macOS (adapters/coreclr/, docs/adapters.md): what is generic, for one kind of
# processor. adapters/coreclr/build.sh links it with a client's own part, and makes one file for both kinds.
# il.c is pure and in the unit tests.
CORECLR_CORE = $(BUILD)/adapters/native/wire.o $(BUILD)/src/core/buf.o $(BUILD)/src/core/slice.o $(BUILD)/src/core/json.o \
               $(BUILD)/src/core/thread.o $(BUILD)/src/core/text.o $(BUILD)/gen/text/langs.o \
               $(call text_obj,adapters) $(BUILD)/src/crypto/sha256.o $(BUILD)/src/crypto/encode.o \
               $(BUILD)/src/crypto/aead.o $(BUILD)/src/crypto/aead_many.o $(MONO_OBJ)
CORECLR_OBJ  = $(BUILD)/adapters/coreclr/il.o $(BUILD)/adapters/coreclr/nap.o $(BUILD)/adapters/coreclr/prof.o \
               $(BUILD)/adapters/coreclr/launch.o
$(CORECLR_OBJ): ALL_CFLAGS += -I. $(if $(filter Darwin,$(UNAME_S)),-D_DARWIN_C_SOURCE)
$(BUILD)/libcoreclr.a: $(CORECLR_CORE) $(BUILD)/adapters/coreclr/il.o $(BUILD)/adapters/coreclr/nap.o
	@rm -f $@
	$(AR) rcs $@ $^
coreclr-parts: $(BUILD)/libcoreclr.a $(CORECLR_OBJ)

$(BUILD)/launch-res.o: adapters/native/launch.rc adapters/native/launch.manifest
	@mkdir -p $(dir $@)
	$(WINDRES) -I adapters/native -o $@ $<

$(BUILD)/sweatbox-res.o: adapters/native/sweatbox.rc adapters/native/sweatbox.manifest
	@mkdir -p $(dir $@)
	$(WINDRES) -I adapters/native -o $@ $<

native-parts: $(BUILD)/libhost.a $(BUILD)/liblaunch.a $(BUILD)/adapters/native/launch.o $(BUILD)/launch-res.o $(BUILD)/sweatbox-res.o \
              $(NATIVE_TEXT)

# SSE arithmetic: a client may run its threads with the x87 unit in single
# precision. The stack is realigned: the client's compiler keeps it at 4 bytes.
adapters-native-x86:
	$(MAKE) BUILD=build/adapters-native/x86 CC=i686-w64-mingw32-gcc AR=i686-w64-mingw32-ar WINDRES=i686-w64-mingw32-windres \
	        CFLAGS="$(CFLAGS) -msse2 -mfpmath=sse -mstackrealign" native-parts

adapters-native-x64:
	$(MAKE) BUILD=build/adapters-native/x64 CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar \
	        WINDRES=x86_64-w64-mingw32-windres native-parts

adapters-native: adapters-native-x86 adapters-native-x64

# The tests' stand-in for the adapter library (adapters/native/tests/).
$(BUILD)/stub/openfsd_adapter.dll: $(BUILD)/adapters/native/tests/stub.o
	@mkdir -p $(dir $@)
	$(CC) -shared -static -static-libgcc -o $@ $^ -Wl,--out-implib,$(BUILD)/stub/libopenfsd_adapter.dll.a
$(BUILD)/adapters/native/tests/stub.o: ALL_CFLAGS += -DOA_BUILD_DLL

adapters-native-stub-x86:
	$(MAKE) BUILD=build/adapters-native/x86 CC=i686-w64-mingw32-gcc CFLAGS="$(CFLAGS) -msse2 -mfpmath=sse -mstackrealign" \
	        build/adapters-native/x86/stub/openfsd_adapter.dll

adapters-native-stub-x64:
	$(MAKE) BUILD=build/adapters-native/x64 CC=x86_64-w64-mingw32-gcc build/adapters-native/x64/stub/openfsd_adapter.dll

# The GUI client (make client, make client-windows; docs/client.md): the
# headless half above (GUI_CORE_OBJ) plus the Nuklear screens, the GLFW
# window and main. Vendored GLFW and Nuklear are compiled with their own
# flags (no warnings, no -Werror); project files see their headers through
# -isystem. Nothing here is in the server binary or needs a graphics library
# to build it. GUI_OS: macos (Cocoa, NSGL), x11 (X11, GLX: Linux and the
# BSDs; needs the X11 and GL headers) or windows (Win32, WGL).
CLIENT_BIN ?= openfsd-client
GUI_UI_SRC  = src/gui/widgets.c src/gui/ui_map.c src/gui/ui_launcher.c src/gui/backend_glfw.c src/gui/fonts.c \
              src/gui/main.c src/gui/app.c src/gui/launcher.c src/gui/mapwin.c src/gui/signin.c src/gui/clients.c src/gui/adchan.c \
              src/gui/updater.c src/gui/fetch.c src/gui/platform.c src/gui/ui_voice.c
# the sweatbox window
SBX_UI_SRC  = src/gui/ui_sbx.c src/gui/ui_sbxctl.c src/gui/ui_sbxbar.c src/gui/ui_sbxwind.c src/gui/ui_sbxground.c src/gui/ui_sbxplace.c src/gui/ui_sbxdots.c src/gui/ui_sbxwait.c src/gui/ui_sbxmap.c src/gui/ui_sbxside.c src/gui/ui_sbxlist.c src/gui/ui_sbxpanel.c src/gui/ui_sbxmenu.c \
              src/gui/ui_sbxadd.c src/gui/ui_sbxlog.c src/gui/ui_sbxdesk.c \
              src/gui/ui_sbxair.c src/gui/ui_sbxairmap.c src/gui/ui_sbxairtab.c src/gui/ui_sbxapt.c src/gui/sbxcanvas.c src/gui/sbxsign.c src/gui/filebox.c \
              src/gui/edkit.c src/gui/eddoc.c src/gui/edsave.c src/gui/ui_sbxaptxp.c src/gui/xpdata.c src/gui/sbxground.c src/gui/navimport.c \
              src/gui/navkeep.c src/gui/ui_sbxnavdata.c src/gui/ui_sbxnavmap.c src/gui/ui_sbxplan.c src/gui/ui_sbxfiled.c src/gui/ui_sbxclear.c src/gui/ui_sbxalong.c
GUI_UI_SRC += src/gui/sbxwin.c $(SBX_UI_SRC)
# the sweatbox terminal
GUI_UI_SRC += src/gui/sbxcli.c src/gui/sbxfiles.c
GUI_UI_OBJ  = $(GUI_UI_SRC:%.c=$(BUILD)/%.o)
NK_OBJ      = $(BUILD)/src/gui/nk_impl.o
$(GUI_UI_OBJ): ALL_CFLAGS += -isystem third_party/nuklear -isystem third_party/glfw/include
ifeq ($(GUI_OS),)
ifeq ($(UNAME_S),Darwin)
GUI_OS = macos
else
GUI_OS = x11
endif
endif
GLFW_COMMON = context.c init.c input.c monitor.c platform.c vulkan.c window.c egl_context.c \
              osmesa_context.c null_init.c null_joystick.c null_monitor.c null_window.c
ifeq ($(GUI_OS),macos)
GLFW_PLAT = cocoa_init.m cocoa_joystick.m cocoa_monitor.m cocoa_window.m cocoa_time.c nsgl_context.m \
            posix_module.c posix_thread.c
GLFW_DEFS = -D_GLFW_COCOA
GUI_LIBS  = -framework AppKit -framework Foundation -framework CoreFoundation -framework CoreGraphics \
            -framework IOKit -framework OpenGL -framework Security -framework CoreServices -lobjc
else ifeq ($(GUI_OS),windows)
GLFW_PLAT = win32_init.c win32_joystick.c win32_module.c win32_monitor.c win32_thread.c win32_time.c \
            win32_window.c wgl_context.c
GLFW_DEFS = -D_GLFW_WIN32
GUI_LIBS  = -lopengl32 -lgdi32 -luser32 -lshell32 -lversion
# the application manifest (UTF-8 paths and arguments) and the icon
WINDRES  ?= $(CC:%gcc=%windres)
GUI_RES   = $(BUILD)/src/gui/client.res.o
$(GUI_RES): src/gui/client.rc src/gui/client.exe.manifest $(BUILD)/gen/openfsd.ico Makefile
	@mkdir -p $(dir $@)
	$(WINDRES) -I $(BUILD)/gen -o $@ $<
else
GLFW_PLAT = x11_init.c x11_monitor.c x11_window.c xkb_unicode.c glx_context.c posix_module.c \
            posix_poll.c posix_thread.c posix_time.c linux_joystick.c
GLFW_DEFS = -D_GLFW_X11 -D_DEFAULT_SOURCE
GUI_LIBS  = -lGL -ldl
endif
GLFW_OBJ   = $(patsubst %,$(BUILD)/third_party/glfw/src/%.o,$(basename $(GLFW_COMMON) $(GLFW_PLAT)))
GLFW_FLAGS = $(GLFW_DEFS) -Ithird_party/glfw/include

$(CLIENT_BIN): $(GUI_UI_OBJ) $(NK_OBJ) $(GUI_CORE_OBJ) $(GLFW_OBJ) $(CLIENT_LIB_OBJ) $(VOICE_LIB_OBJ) $(GUI_RES)
	$(CC) $(LDFLAGS) -o $@ $^ $(GUI_LIBS) $(LDLIBS)

client: $(CLIENT_BIN)

# On Linux, without Apple's SDK (tools/macos/); on a Mac, make client.
client-macos:
	settings=$$(tools/macos/tools.sh build/macos-tools) && eval "$$settings" && tools/macos/build.sh "$(VERSION)" openfsd-client

# What that is built with, compared with Apple's SDK. On a Mac.
macos-check:
	bash tools/macos/check.sh

client-windows:
	$(MAKE) BUILD=build/win CC=x86_64-w64-mingw32-gcc GUI_OS=windows CLIENT_BIN=openfsd-client.exe \
	        LDLIBS="-lws2_32 -lbcrypt -ladvapi32 -liphlpapi -ldnsapi" LDFLAGS="-mwindows" openfsd-client.exe
	tools/win64-vectors.sh x86_64-w64-mingw32-objdump openfsd-client.exe

$(NK_OBJ): src/gui/nk_impl.c src/gui/nk.h Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(PATH_MAP) $(WIN64_ASM) -std=c99 -Isrc -Ithird_party/nuklear $(CFLAGS) -w -c -o $@ $<

$(BUILD)/third_party/glfw/src/%.o: third_party/glfw/src/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(PATH_MAP) $(WIN64_ASM) $(GLFW_FLAGS) $(CFLAGS) -w -c -o $@ $<

$(BUILD)/third_party/glfw/src/%.o: third_party/glfw/src/%.m Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(PATH_MAP) $(WIN64_ASM) $(GLFW_FLAGS) $(CFLAGS) -w -c -o $@ $<

# A demo network for the client: a v2 server on loopback with simulated
# pilots that fly, file flight plans and talk (tests/gui/demo.c).
GUI_DEMO_OBJ = $(BUILD)/tests/gui/demo.o $(BUILD)/tests/unit/gui_world.o
$(BUILD)/tests/gui/demo.o: ALL_CFLAGS += -Itests/unit

$(BUILD)/gui-demo: $(GUI_DEMO_OBJ) $(GUI_CORE_OBJ) $(LIB_OBJ) $(VOICE_LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(VOICE_LIBS) $(LDLIBS)

gui-demo: $(BUILD)/gui-demo

# The launcher's clients without its window (tests/gui/clients.c): starts an
# adapter as the launcher does and prints what its row says. clients-check
# runs it with the fake adapter (tests/gui/clients.sh); no display needed.
CLIENTS_TEST_OBJ = $(BUILD)/tests/gui/clients.o $(BUILD)/src/gui/clients.o $(BUILD)/src/gui/adchan.o \
                   $(BUILD)/src/gui/updater.o $(BUILD)/src/gui/fetch.o $(BUILD)/src/gui/platform.o
$(BUILD)/clients-test: $(CLIENTS_TEST_OBJ) $(GUI_CORE_OBJ) $(CLIENT_LIB_OBJ) $(VOICE_LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(VOICE_LIBS) $(filter-out -lGL -ldl,$(GUI_LIBS)) $(LDLIBS)

# Input that comes faster than frames, on the real widgets (tests/gui/input.c); no display needed.
$(BUILD)/tests/gui/input.o: ALL_CFLAGS += -isystem third_party/nuklear
$(BUILD)/input-test: $(BUILD)/tests/gui/input.o $(BUILD)/src/gui/widgets.o $(BUILD)/src/gui/input.o $(NK_OBJ) $(CLIENT_LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

# The sweatbox window's real screens, driven without a display (tests/gui/bench.h).
SBXUI_OBJ = $(patsubst %,$(BUILD)/tests/gui/%.o,sbxui sbxui_apt sbxui_air sbxui_lost sbxui_any sbxui_xp sbxui_nav sbxui_places sbxui_world sbxui_manual \
                                               sbxui_draw sbxui_fms sbxui_along sbxui_frame sbxui_wind sbxui_clear sbxui_panel sbxui_map sbxui_moment sbxui_press sbxui_busy \
                                               bench desk) $(BUILD)/tests/unit/nav_world.o
$(SBXUI_OBJ): ALL_CFLAGS += -isystem third_party/nuklear
$(BUILD)/sbxui: $(SBXUI_OBJ) $(SBX_UI_SRC:%.c=$(BUILD)/%.o) $(NK_OBJ) \
                $(patsubst %,$(BUILD)/src/gui/%.o,widgets fonts platform input model geo geo_data png sbxview filelist sbxctl sbxact sbxadd sbxplace sbxdots sbxroute sbxpose \
                                                  aptedit airedit airgen fetch unzip sbxnav sbxtry sbxfiled sbxclear) $(BUILD)/src/app/keys.o \
                $(filter $(BUILD)/src/client/sweatbox.o $(BUILD)/src/v2/%.o $(BUILD)/src/proto/%.o $(BUILD)/src/sweatbox/%.o $(BUILD)/src/core/%.o \
                         $(BUILD)/src/crypto/%.o,$(LIB_OBJ)) $(MONO_OBJ) $(TEXT_BOTH) $(call text_obj,gui)
	$(CC) $(LDFLAGS) -o $@ $^ $(filter-out -lGL -ldl,$(GUI_LIBS)) $(LDLIBS)

# ... and against a real server (tests/gui/live.sh).
$(BUILD)/tests/gui/live.o: ALL_CFLAGS += -isystem third_party/nuklear
$(BUILD)/sbxlive: $(BUILD)/tests/gui/live.o $(BUILD)/tests/gui/bench.o $(SBX_UI_SRC:%.c=$(BUILD)/%.o) $(NK_OBJ) \
                  $(BUILD)/src/gui/widgets.o $(BUILD)/src/gui/fonts.o $(BUILD)/src/gui/platform.o \
                  $(BUILD)/src/gui/input.o $(BUILD)/src/gui/fetch.o $(GUI_CORE_OBJ) $(CLIENT_LIB_OBJ) $(VOICE_LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $(sort $^) $(VOICE_LIBS) $(filter-out -lGL -ldl,$(GUI_LIBS)) $(LDLIBS)

# The sweatbox terminal alone (tests/gui/cli.py); no OpenGL needed.
$(BUILD)/sbxcli: $(patsubst %,$(BUILD)/%.o,tests/gui/cli src/gui/app src/gui/sbxcli src/gui/sbxfiles src/gui/platform \
                                              src/gui/navimport src/gui/navkeep src/gui/xpdata src/gui/fetch src/gui/widgets) $(NK_OBJ) $(GUI_CORE_OBJ) $(CLIENT_LIB_OBJ) $(VOICE_LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $(sort $^) $(VOICE_LIBS) $(filter-out -lGL -ldl,$(GUI_LIBS)) $(LDLIBS)

sbx-check: $(BUILD)/sbxui
	@sh tests/gui/sbxui.sh $(BUILD)/sbxui

# The pictures of docs/sweatbox-manual.md, all of them, after a change to the window. Needs pngquant, opens no window.
manual-pictures: $(BUILD)/sbxui
	@sh tests/gui/manual.sh $(BUILD)/sbxui docs/images/sweatbox

# The same under AddressSanitizer and UBSan: `make asan` has the unit tests only.
sbx-asan:
	$(MAKE) BUILD=$(BUILD)/asan OPT="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all" \
	        LDFLAGS="-fsanitize=address,undefined" sbx-check

# Five programs that share nothing: with -j they run side by side.
clients-check: clients-check-input sbx-check clients-check-live clients-check-cli clients-check-launcher

clients-check-input: $(BUILD)/input-test
	$(BUILD)/input-test

clients-check-live: $(BUILD)/sbxlive $(BIN)
	BUILD=$(abspath $(BUILD)) bash tests/gui/live.sh

clients-check-cli: $(BUILD)/sbxcli $(BIN)
	python3 tests/gui/cli.py $(BUILD)/sbxcli ./$(BIN)

clients-check-launcher: $(BUILD)/clients-test
	bash tests/gui/clients.sh

# The overview page's script, run by node against a stand-in for the page, the
# stream and the map (tests/web/live_check.js). Without node it says so and
# passes, except in CI.
web-check: $(TEXT_TOOL)
	@if command -v node >/dev/null 2>&1; then BUILD=$(BUILD) TEXT_ARGS="$(TEXT_ARGS)" node tests/web/live_check.js; \
	elif [ -n "$$CI" ]; then echo "web-check: no node here, and CI has to run it" >&2; exit 1; \
	else echo "web-check: NOT RUN: it needs node"; fi

# The one change to the vendored GLFW (third_party/glfw/README.md).
pixelformat-check:
	CC="$(CC)" bash tests/gui/pixelformat.sh $(BUILD)/pixelformat

# The adapters of a release: how they are built, checked, signed and installed, with made-up ones.
adapters-check: $(BUILD)/release-sign $(BUILD)/clients-test
	bash tests/gui/adapters-release.sh

FUZZ_SECONDS ?= 60
# in the order in which they are read
NAV_XP    = $(addprefix tests/fixtures/sweatbox/nav/xplane/,cycle_info.txt airspaces/airspace.txt earth_fix.dat earth_nav.dat earth_awy.dat earth_hold.dat \
                       earth_mora.dat earth_aptmeta.dat CIFP/XXDB.dat CIFP/XXNB.dat)
FUZZ_OBJ = $(BUILD)/tests/fuzz/fuzz.o $(BUILD)/tests/unit/nav_world.o $(BUILD)/tests/unit/apt_pack.o \
           $(filter-out $(BUILD)/src/transport/driver.o, \
             $(filter $(BUILD)/src/core/% $(BUILD)/src/proto/% $(BUILD)/src/crypto/% \
                       $(BUILD)/src/v2/% $(BUILD)/src/transport/% $(BUILD)/src/sweatbox/% \
                       $(BUILD)/src/cluster/raft_wire.o $(BUILD)/src/ctl/wire.o $(BUILD)/src/ctl/vwire.o,$(LIB_OBJ))) $(MONO_OBJ) \
           $(BUILD)/src/client/stun.o $(BUILD)/src/net/portmap_wire.o $(BUILD)/src/net/udp.o $(BUILD)/src/net/xdp.o \
           $(BUILD)/src/net/sock.o $(BUILD)/src/gui/unzip.o $(TEXT_BOTH) $(call text_obj,gui)

$(BUILD)/tests/fuzz/fuzz.o: ALL_CFLAGS += -Itests/unit
$(BUILD)/fuzz: $(FUZZ_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

fuzz:
	$(MAKE) BUILD=build/fuzz OPT="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all" \
	        LDFLAGS="-fsanitize=address,undefined" build/fuzz/fuzz
	./build/fuzz/fuzz -t $(FUZZ_SECONDS) -o build/fuzz $(wildcard tests/fixtures/packets/*.tsv) \
	    $(wildcard tests/fixtures/v2/messages/*.txt) $(wildcard tests/fixtures/v2/state/*.tsv) \
	    $(wildcard tests/fixtures/v2/voice/*.tsv) tests/fixtures/v2/opus.tsv tests/fixtures/ctl/voice.tsv \
	    $(wildcard $(addprefix tests/fixtures/sweatbox/*,.apt .air .apt.dat .json)) tests/fixtures/sweatbox/nav/arinc424.txt \
	    tests/fixtures/sweatbox/wind/grib.tsv \
	    $(NAV_XP)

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

# The licence of X-Plane's airports (third_party/xplane-airports), which an administrator reads before accepting it.
AIRPORTS_H = $(BUILD)/gen/airports_licence.h
$(AIRPORTS_H): $(EMBED) third_party/xplane-airports/COPYING
	@mkdir -p $(dir $@)
	$(EMBED) $@ AIRPORTS_COPYING=third_party/xplane-airports/COPYING

$(BUILD)/src/app/airports.o: $(AIRPORTS_H)

# locale/ -> $(BUILD)/gen/text/*.{h,c}. The tool leaves a file alone when nothing in it changes, so a changed text
# compiles again only what has texts of its component.
$(TEXT_TOOL): tools/text.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c99 -D_POSIX_C_SOURCE=200809L -O2 -o $@ $<

$(TEXT_STAMP): $(TEXT_TOOL) $(LOCALE_EN) $(LOCALE_MORE) $(BUILD)/gen/text/args
	@mkdir -p $(dir $@)
	$(TEXT_TOOL) $(TEXT_ARGS) --c $(dir $@)
	@touch $@

$(BUILD)/gen/text/args: FORCE
	@mkdir -p $(dir $@)
	@echo '$(TEXT_ARGS)' | cmp -s - $@ || echo '$(TEXT_ARGS)' > $@

TEXT_FILES = $(addprefix $(BUILD)/gen/text/,langs $(TEXT_COMPS))
$(TEXT_FILES:%=%.h) $(TEXT_FILES:%=%.c): $(TEXT_STAMP) ;

$(TEXT_FILES:%=%.o): %.o: %.c
	$(CC) $(filter-out -Woverlength-strings,$(ALL_CFLAGS)) -MMD -MP -c -o $@ $<

# The same in C#, for the .NET adapters (adapters/managed): a class with the texts of one component.
$(BUILD)/gen/text/cs/%.cs: $(TEXT_TOOL) $(LOCALE_EN) $(LOCALE_MORE) $(BUILD)/gen/text/args
	@mkdir -p $(dir $@)
	$(TEXT_TOOL) $(TEXT_ARGS) --cs $* $@
	@touch $@

# The texts of [ctl...] into install.sh, which has to be one file.
text: $(TEXT_TOOL)
	$(TEXT_TOOL) $(TEXT_ARGS) --sh install.sh

# locale/ against the code: every text is used, install.sh has its texts, no text is written elsewhere.
text-check: $(TEXT_TOOL)
	BUILD=$(BUILD) TEXT_ARGS="$(TEXT_ARGS)" python3 tests/locale/check.py

# The GUI client's coastlines and borders (third_party/naturalearth), the same way.
GEO_H = $(BUILD)/gen/gui_geo.h
$(GEO_H): $(EMBED) third_party/naturalearth/geo.bin
	@mkdir -p $(dir $@)
	$(EMBED) $@ GEO_BIN=third_party/naturalearth/geo.bin

$(BUILD)/src/gui/geo_data.o: $(GEO_H)

# The GUI client's fonts (third_party/fonts), the same way.
FONTS_H = $(BUILD)/gen/gui_fonts.h
$(FONTS_H): $(EMBED) third_party/fonts/Inter-Regular.ttf third_party/fonts/Inter-SemiBold.ttf \
            third_party/fonts/JetBrainsMonoNL-Medium.ttf
	@mkdir -p $(dir $@)
	$(EMBED) $@ FONT_REGULAR=third_party/fonts/Inter-Regular.ttf FONT_SEMIBOLD=third_party/fonts/Inter-SemiBold.ttf \
	    FONT_MONO=third_party/fonts/JetBrainsMonoNL-Medium.ttf

$(BUILD)/src/gui/fonts.o: $(FONTS_H)

# The licences of what is built into the GUI client: compiled in
# (openfsd-client --licenses), and a file in its packages (tools/client-dist.sh).
NOTICES    = $(BUILD)/gen/third-party-licenses.txt
NOTICES_H  = $(BUILD)/gen/gui_notices.h
NOTICES_OF = opus/COPYING miniaudio/LICENSE monocypher/LICENCE.md glfw/LICENSE.md nuklear/LICENSE \
             fonts/OFL-Inter.txt fonts/OFL-JetBrainsMono.txt
$(NOTICES): $(NOTICES_OF:%=third_party/%) Makefile
	@mkdir -p $(dir $@)
	@{ echo "The openfsd client has these in it, each under its own licence:"; \
	   for f in $(NOTICES_OF); do printf '\n\n======== %s ========\n\n' "$$f"; cat "third_party/$$f"; done; } > $@

$(NOTICES_H): $(EMBED) $(NOTICES)
	$(EMBED) $@ NOTICES_TXT=$(NOTICES)

$(BUILD)/src/gui/main.o: $(NOTICES_H)

# The client's icon, drawn by a host tool: openfsd.ico is in the Windows
# program and its installer, openfsd.icns in the macOS bundle
# (tools/client-dist.sh asks for them by name).
$(BUILD)/tools/icon: tools/icon.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=c99 -O2 -o $@ $<

$(BUILD)/gen/openfsd.ico $(BUILD)/gen/openfsd.icns: $(BUILD)/gen/openfsd.%: $(BUILD)/tools/icon
	@mkdir -p $(dir $@)
	$(BUILD)/tools/icon $* $@

$(SQLITE_OBJ): third_party/sqlite/sqlite3.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(PATH_MAP) $(WIN64_ASM) $(SQLITE_FLAGS) $(CFLAGS) -w -c -o $@ $<

$(BUILD)/third_party/monocypher/%.o: third_party/monocypher/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(PATH_MAP) $(WIN64_ASM) $(MONO_FLAGS) $(CFLAGS) -w -c -o $@ $<

$(BUILD)/third_party/opus/%.o: third_party/opus/%.c Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(PATH_MAP) $(WIN64_ASM) $(OPUS_FLAGS) $(CFLAGS) -w -c -o $@ $<

$(MA_OBJ): src/audio/ma_impl.c src/audio/ma.h Makefile
	@mkdir -p $(dir $@)
	$(CC) $(OPT) $(PATH_MAP) $(WIN64_ASM) -std=gnu99 -fvisibility=hidden -Isrc -Ithird_party/miniaudio $(CFLAGS) -w -c -o $@ $<

$(BUILD)/%.o: %.c | $(TEXT_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -MMD -MP -c -o $@ $<

contract: $(BIN)
	python3 tests/contract/options_check.py ./$(BIN)
	python3 tests/contract/openapi_check.py ./$(BIN)

# The schemas of the sweatbox's files (docs/schemas/) against the unit tests' files. Needs jsonschema (pip).
schemas-check:
	python3 tests/contract/schema_check.py

crash-test: $(BIN)
	python3 tests/crash/crash_restart.py ./$(BIN)

# A server moves to another place while people write to it, and either one is killed (docs/handoff.md).
handoff-check: $(BIN)
	python3 tests/handoff/drill.py ./$(BIN)

# A server restarts, or moves, and nobody online is told (docs/v2-server.md, "Restarts").
quiet-check: $(BIN) $(BUILD)/adapter-probe
	python3 tests/quiet/drill.py ./$(BIN) $(BUILD)/adapter-probe

$(BUILD)/idle-silent: $(BUILD)/tests/idle/silent.o $(ADAPTER_LIB_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(VOICE_LIBS) $(ADAPTER_LIBS)

idle-check: $(BIN) $(BUILD)/adapter-probe $(BUILD)/idle-silent
	python3 tests/idle/idle_check.py ./$(BIN) $(BUILD)/adapter-probe $(BUILD)/idle-silent

dns-check: $(BIN) $(BUILD)/adapter-probe
	python3 tests/dns/check.py ./$(BIN) $(BUILD)/adapter-probe

sweatbox-check: $(BIN) $(BUILD)/adapter-probe
	python3 tests/sweatbox/e2e.py ./$(BIN) $(BUILD)/adapter-probe

# The Linux server bundle install.sh installs (the release workflow builds it
# statically in Alpine): dist/openfsd-linux-ARCH.tar.gz.
DIST_ARCH ?= $(shell uname -m | sed 's/arm64/aarch64/; s/amd64/x86_64/')
DIST_OUT  ?= dist/openfsd-linux-$(DIST_ARCH).tar.gz
dist: $(BIN)
	sh tools/dist.sh ./$(BIN) $(VERSION) $(DIST_OUT)

# install.sh (openfsdctl) against this tree: lint, its helpers, and every
# setting, API path, log line and CLI command it relies on (AGENTS.md).
ctl-check:
	bash tests/ctl/check.sh

hygiene:
	@! git ls-files | grep -E '\.(exe|dll|nupkg|pdb|db|db-wal|db-shm|db-journal|sqlite3?|pem|key|p12)$$|^\.research/|^docs/(design|research|security)/|(^|/)\.env(\..*)?$$' || \
	    (echo "hygiene: binaries, databases, secrets, .research or private docs tracked" && false)
	@! grep -nE '\b(strcpy|strcat|sprintf|vsprintf|gets|atoi|atol|strtok)\s*\(' $(LIB_SRC) src/main.c $(wildcard src/gui/*.c) $(VOICE_SRC) || \
	    (echo "hygiene: banned libc call (see AGENTS.md)" && false)
	@sh tools/license-headers.sh --check

# This repository's git hooks: SPDX license headers on staged source files (.githooks/pre-commit), and the
# version in progress before a push to dev or beta when there is none (.githooks/pre-push).
hooks:
	git config core.hooksPath .githooks

clean:
	rm -rf $(BUILD) openfsd openfsd.exe openfsd-client openfsd-client.exe

-include $(TEXT_FILES:%=%.d) $(filter-out $(SQLITE_OBJ:.o=.d) $(MONO_OBJ:.o=.d),$(LIB_OBJ:.o=.d)) $(MAIN_OBJ:.o=.d) $(VOICE_OBJ:.o=.d) $(GUI_CORE_OBJ:.o=.d) $(GUI_UI_OBJ:.o=.d) $(GUI_DEMO_OBJ:.o=.d) $(SBXUI_OBJ:.o=.d) $(wildcard $(BUILD)/tests/gui/*.d) $(BUILD)/tests/adapter/probe.d $(BUILD)/tests/idle/silent.d $(TEST_OBJ:.o=.d) $(BENCH_OBJ:.o=.d) $(LOAD_OBJ:.o=.d) $(UDPB_OBJ:.o=.d) $(APTDAT_OBJ:.o=.d) \
         $(SIM_OBJ:.o=.d) $(BUILD)/tests/sim/main.d $(BUILD)/tools/motion-replay.d $(WRITER_OBJ:.o=.d) \
         $(CDRV_OBJ:.o=.d) $(NATIVE_OBJ:.o=.d) $(BUILD)/adapters/native/tests/stub.d
