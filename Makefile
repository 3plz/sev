CC ?= gcc
CFLAGS ?= -Wall -Wextra
UNAME_S := $(shell uname -s)

APP_SRCS := ./src/*.c ./src/clay/*.c ./src/command/*.c ./src/display/*.c ./src/explorer/*.c ./src/lsp/*.c ./src/lsp/install/*.c ./src/platform/*.c ./src/terminal/*.c ./src/text/*.c
TS_JSON_INC := -I./vendored/tree-sitter-json/bindings/c
TS_JSON_SRC := ./vendored/tree-sitter-json/src/parser.c
APP_LIBS := -lSDL3 -lSDL3_image -lSDL3_ttf -lchibi-scheme -ltree-sitter -ltree-sitter-scheme -lpcre2-8 -lm
TEST_LIBS := -lchibi-scheme -ltree-sitter -ltree-sitter-scheme -lSDL3 -lpcre2-8 -lm

ifeq ($(UNAME_S),Darwin)
PLATFORM_SRCS := ./src/platform/macos.m
PLATFORM_LIBS := -framework Cocoa
else ifeq ($(shell pkg-config --exists x11 2>/dev/null && echo yes),yes)
PLATFORM_CFLAGS := -DHAVE_X11=1
PLATFORM_LIBS := -lX11
endif

.PHONY: compile build debug build-debug vg run clean test test-text test-scheme test-lsp test-terminal stage-scheme website-sync-wasm website-dev website-build

# Normal build
compile: build run

build: stage-scheme
	mkdir -p ./out
	$(CC) $(CFLAGS) $(PLATFORM_CFLAGS) $(TS_JSON_INC) $(APP_SRCS) $(PLATFORM_SRCS) $(TS_JSON_SRC) -o ./out/sev $(LDFLAGS) $(APP_LIBS) $(PLATFORM_LIBS)

# Debug build with AddressSanitizer
debug: build-debug run

build-debug: stage-scheme
	mkdir -p ./out
	$(CC) -g -O0 -fno-omit-frame-pointer -fsanitize=address $(CFLAGS) $(PLATFORM_CFLAGS) $(TS_JSON_INC) $(APP_SRCS) $(PLATFORM_SRCS) $(TS_JSON_SRC) -o ./out/sev $(LDFLAGS) $(APP_LIBS) $(PLATFORM_LIBS)

vg:
	valgrind --leak-check=full --track-origins=yes --show-leak-kinds=all --log-file="vglog" ./out/sev

run:
	./out/sev

clean:
	rm -rf ./out/sev ./out/sev_test ./out/sev_scheme_test ./out/sev_lsp_test ./out/sev_terminal_test ./out/scheme

# Unit tests
test: test-text test-scheme test-lsp test-terminal

test-text:
	mkdir -p ./out
	$(CC) $(CFLAGS) -I./test/unity -I./src $(TS_JSON_INC) \
	    ./test/unity/unity.c ./test/test_dead_keystroke.c ./test/test_stubs.c \
	    ./src/text/*.c $(TS_JSON_SRC) \
	    -o ./out/sev_test \
	    $(LDFLAGS) $(TEST_LIBS) \
	    && ./out/sev_test

# Scheme-layer tests. Stages only the .scm/.sld files the chibi module
# loader needs into ./out/scheme — no dependency on the main editor build.
stage-scheme:
	mkdir -p ./out/scheme/editor/vim ./out/scheme/editor/theme
	cp ./scheme/init.scm ./out/scheme/init.scm
	cp ./scheme/editor/*.scm ./out/scheme/editor/
	cp ./scheme/editor/*.sld ./out/scheme/editor/
	cp ./scheme/editor/vim/*.scm ./out/scheme/editor/vim/
	cp ./scheme/editor/theme/*.scm ./out/scheme/editor/theme/

test-scheme: stage-scheme
	mkdir -p ./out
	$(CC) $(CFLAGS) -I./test/unity -I./src $(TS_JSON_INC) \
	    ./test/unity/unity.c \
	    ./test/test_scheme_vim_motion.c \
	    ./test/scheme_test_init.c \
	    ./test/test_stubs.c \
	    ./src/text/*.c $(TS_JSON_SRC) \
	    -o ./out/sev_scheme_test \
	    $(LDFLAGS) $(TEST_LIBS) \
	    && ./out/sev_scheme_test

test-lsp:
	mkdir -p ./out
	$(CC) $(CFLAGS) -I./test/unity -I./src \
	    ./test/unity/unity.c \
	    ./test/test_lsp.c \
	    ./src/lsp/lsp_json.c \
	    ./src/lsp/lsp_protocol.c \
	    -o ./out/sev_lsp_test \
	    $(LDFLAGS) \
	    && ./out/sev_lsp_test

test-terminal:
	mkdir -p ./out
	$(CC) $(CFLAGS) -I./test/unity -I./src \
	    ./test/unity/unity.c \
	    ./test/test_terminal.c \
	    ./src/terminal/terminal_keys.c \
	    -o ./out/sev_terminal_test \
	    $(LDFLAGS) \
	    && ./out/sev_terminal_test

# Website
website-sync-wasm:
	cp build-wasm/Sev.html build-wasm/Sev.js build-wasm/Sev.wasm build-wasm/Sev.data website/public/demo/

website-dev: website-sync-wasm
	cd website && bun run dev

website-build: website-sync-wasm
	cd website && bun run build
