# hitman-server: HITMAN 3 (PS5) local online service.
#
#   make                 PS5 payload, hitman-server.elf (ps5-payload-sdk v0.43+ with the jansson/sqlite3 ports)
#   make hitman-qjs.elf  PS5 payload with Peacock in it (build peacock/ first, see peacock/PS5-CHANGES.md)
#   make host            the same server for macOS/Linux, build/hitman-server-host
#   make test            both on this computer: protocol, proxy, stubs, and Peacock end to end
#
# A payload only starts on firmwares its SDK knows (scripts/check-firmware.py). 14.xx needs ps5-payload-sdk newer than
# v0.50: its master at dfcd88c5 or the first release after it, with the ports linked in.

# The payload links the SDK's ported jansson and sqlite3, so use the first SDK that has them.
SDK_CANDIDATES := $(PS5_PAYLOAD_SDK) $(HOME)/ps5sdk-projects/ps5-payload-sdk /opt/ps5-payload-sdk
PS5_SDK ?= $(patsubst %/target/user/homebrew/include/jansson.h,%,$(firstword \
             $(foreach s,$(SDK_CANDIDATES),$(wildcard $(s)/target/user/homebrew/include/jansson.h))))
LLVM_CONFIG     ?= $(firstword $(wildcard /opt/homebrew/opt/llvm/bin/llvm-config /usr/local/opt/llvm/bin/llvm-config) llvm-config)
export LLVM_CONFIG

ELF  := hitman-server.elf
HOST := build/hitman-server-host

SRCS := src/main.c src/config.c src/log.c src/util.c src/http.c src/proxy.c src/backend.c src/db.c src/handlers.c src/patcher.c src/diag.c src/profiles.c
DEPS := $(SRCS) src/hs.h src/diag.h build/schema_sql.h

CFLAGS ?= -O2 -g
# Build paths stay out of the binaries (debug info would otherwise carry the builder's home dir).
PREFIX_MAP := -ffile-prefix-map=$(HOME)=~ -ffile-prefix-map=$(abspath $(CURDIR)/..)=.
CFLAGS += -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Werror -Isrc -Ibuild $(PREFIX_MAP)

# Host libraries: SQLite from the system, jansson from Homebrew or the distro.
HOST_CFLAGS  ?= $(shell pkg-config --cflags jansson 2>/dev/null || echo -I/opt/homebrew/include)
HOST_LDFLAGS ?= $(shell pkg-config --libs-only-L jansson 2>/dev/null || echo -L/opt/homebrew/lib)

all: $(ELF)

build/schema_sql.h: db/schema.sql
	@mkdir -p build
	{ printf 'static const char SCHEMA_SQL[] =\n'; \
	  sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/  "/' -e 's/$$/\\n"/' $<; \
	  printf ';\n'; } > $@

$(ELF): $(DEPS)
	@test -n "$(PS5_SDK)" || { echo "no ps5-payload-sdk with the jansson/sqlite3 ports; set PS5_SDK"; exit 1; }
	$(PS5_SDK)/bin/prospero-clang $(CFLAGS) -isystem $(PS5_SDK)/target/user/homebrew/include \
	  -o $@ $(SRCS) -ljansson -lsqlite3 -lSceUserService -lSceSystemService

host: $(HOST)

$(HOST): $(DEPS)
	$(CC) $(CFLAGS) $(HOST_CFLAGS) -o $@ $(SRCS) $(HOST_LDFLAGS) -ljansson -lsqlite3 -lpthread

# The add-on entitlement stub (x86stub.h) runs on the host: x86-64 natively, Rosetta on arm64.
stubtest: build/stub_test
	./build/stub_test

build/stub_test: test/stub_test.c src/x86stub.h
	@mkdir -p build
	$(CC) -arch x86_64 -O1 -g -fno-omit-frame-pointer -Wall -Wextra -Werror -Isrc -o $@ test/stub_test.c

# The patcher against a simulated game (test/patcher_test.c): when the PSN hooks go in, the sign-in the game
# keeps, and what the log says when nothing arrives. "build/patcher_test -v" prints every scene's log.
patchtest: build/patcher_test
	./build/patcher_test

build/patcher_test: test/patcher_test.c src/patcher.c src/x86stub.h src/hs.h src/diag.h $(wildcard test/ps5stub/*/*.h)
	@mkdir -p build
	$(CC) -arch x86_64 -O1 -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Werror -D__PROSPERO__=1 -Dusleep=sim_usleep \
	  -Itest/ps5stub -Isrc $(HOST_CFLAGS) -o $@ test/patcher_test.c

# The Kraken decoder (games run from their .pkg) on blocks of a real package, and on damaged ones.
krakentest: build/kraken_test
	./build/kraken_test test/kraken_blocks.bin

build/kraken_test: test/kraken_test.c src/kraken.h
	@mkdir -p build
	$(CC) -O2 -g -fsanitize=undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -Isrc -o $@ test/kraken_test.c

# The watchdog finds hitman-qjs under whatever name it was uploaded with.
findtest: build/find_qjs_test
	./build/find_qjs_test

build/find_qjs_test: test/find_qjs_test.c src/backend.c src/hs.h
	@mkdir -p build
	$(CC) -O1 -g -Wall -Wextra -Werror -Isrc $(HOST_CFLAGS) -DHS_PM_PAYLOADS='"build/pmtest"' -o $@ test/find_qjs_test.c -lpthread

# ---- hitman-qjs: Peacock on the console (QuickJS). One ELF with the Node-compat shim (js/), the
# Peacock bundle (peacock/chunk0.js) and Mozilla's CA bundle built in.
QJS_ELF  := hitman-qjs.elf
QJS_HOST := build/qjs-hitman-host
QJSDIR   := $(CURDIR)/third_party/quickjs
QJS_LIB  := $(QJSDIR)/quickjs.c $(QJSDIR)/libregexp.c $(QJSDIR)/libunicode.c $(QJSDIR)/dtoa.c
QJS_JS   := js/v8sort.js js/node-shim.js js/node-helpers.js js/vendor/buffer.js js/node-modules.js js/ps5pkg.js
PEACOCK_BUNDLE ?= peacock/chunk0.js
QJS_CFLAGS := -O2 -g -std=gnu11 -I$(QJSDIR) -I$(CURDIR)/src -I$(CURDIR)/build $(PREFIX_MAP)

build/qjs_embed.c: tools/embed_js.py $(QJS_JS) $(PEACOCK_BUNDLE)
	@mkdir -p build
	python3 -I tools/embed_js.py $@ v8sort.js=js/v8sort.js node-shim.js=js/node-shim.js \
	  node-helpers.js=js/node-helpers.js buffer.js=js/vendor/buffer.js node-modules.js=js/node-modules.js ps5pkg.js=js/ps5pkg.js \
	  chunk0.js=$(PEACOCK_BUNDLE)

build/qjs_cacert.c: third_party/cacert/cacert.pem
	@mkdir -p build
	python3 -I -c "import sys; d=open(sys.argv[1],'rb').read(); o=open(sys.argv[2],'w'); \
	  o.write('// Mozilla CA bundle via curl.se (MPL-2.0), from third_party/cacert/cacert.pem\\n'); \
	  o.write('const unsigned int QJS_CA_BUNDLE_LEN = %d;\\nconst char QJS_CA_BUNDLE[] = {' % len(d)); \
	  o.write(','.join(str(b) for b in d) + ',0};\\n')" $< $@

PEACOCK_DIR ?= peacock
build/qjs_files.c: tools/embed_files.py $(PEACOCK_BUNDLE)
	@mkdir -p build
	python3 -I tools/embed_files.py build/qjs_files.S $@ \
	  resources/dynamic_resources_h1.rpkg=$(PEACOCK_DIR)/resources/dynamic_resources_h1.rpkg \
	  resources/dynamic_resources_h2.rpkg=$(PEACOCK_DIR)/resources/dynamic_resources_h2.rpkg \
	  resources/dynamic_resources_h3.rpkg=$(PEACOCK_DIR)/resources/dynamic_resources_h3.rpkg \
	  resources/contracts.prp=$(PEACOCK_DIR)/resources/contracts.prp resources/locale.json=$(PEACOCK_DIR)/resources/locale.json \
	  resources/challenges=$(PEACOCK_DIR)/resources/challenges resources/mastery=$(PEACOCK_DIR)/resources/mastery \
	  resources/ps5_store_strings.json=$(PEACOCK_DIR)/components/ps5/ps5_store_strings.json \
	  webui/dist=$(PEACOCK_DIR)/webui/dist
build/qjs_files.S: build/qjs_files.c

$(QJS_ELF): src/qjs_main.c src/qjs_diag.c src/qjs_host.c src/kraken.h src/qjs_hash.h src/qjs_embed.h src/qjs_log.c build/qjs_embed.c build/qjs_cacert.c build/qjs_files.c build/qjs_files.S $(QJS_LIB)
	@test -n "$(PS5_SDK)" || { echo "no ps5-payload-sdk; set PS5_SDK"; exit 1; }
	$(PS5_SDK)/bin/prospero-clang $(QJS_CFLAGS) -DHS_HAVE_CURL -DHS_HAVE_ZSTD -DHS_CA_BUNDLE -isystem $(PS5_SDK)/target/user/homebrew/include \
	  -o $@ src/qjs_main.c src/qjs_diag.c src/qjs_host.c src/qjs_log.c build/qjs_embed.c build/qjs_cacert.c build/qjs_files.c $(CURDIR)/build/qjs_files.S $(QJS_LIB) \
	  -lcurl -lssl -lcrypto -lz -lzstd -lpsl -lSceUserService

# The same backend for the Mac (tests): reads js/ and the bundle from disk.
qjs-host: $(QJS_HOST)
$(QJS_HOST): src/qjs_test_main.c src/qjs_diag.c src/qjs_host.c src/kraken.h src/qjs_hash.h $(QJS_LIB)
	@mkdir -p build
	$(CC) $(QJS_CFLAGS) -DQJS_HOST_STANDALONE -DHS_HAVE_CURL -DHS_HAVE_ZSTD $$(curl-config --cflags) $$(pkg-config --cflags libzstd) -o $@ src/qjs_test_main.c src/qjs_diag.c src/qjs_host.c $(QJS_LIB) -lm -lpthread $$(curl-config --libs) $$(pkg-config --libs libzstd)

# What the server tells the app for its screens and a report: /__eboot, crash records. Needs node.
diagtest: $(HOST)
	python3 -I test/diag_test.py $(HOST)

# The resource package's status and where a running game is found, on a stand-in console.
ps5pkgtest: $(QJS_HOST)
	python3 -I ../tests/ps5pkg_status.py

test: $(HOST) $(QJS_HOST) stubtest patchtest findtest krakentest diagtest ps5pkgtest
	python3 -I test/flow_test.py $(HOST)
	python3 -I test/proxy_test.py $(HOST)
	python3 -I ../tests/ps5_peacock_e2e.py
	python3 -I ../tests/ps5_peacock_e2e.py --qjs

.PHONY: qjs-host

clean:
	rm -rf build $(ELF)

.PHONY: all host test stubtest patchtest findtest krakentest diagtest ps5pkgtest clean
