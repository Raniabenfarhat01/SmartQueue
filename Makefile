# SmartQueue - desktop application in C with raylib
#   make            build the application (./smartqueue)
#   make run        build and start it
#   make unit       terminal tests (queue, data file, auth, file I/O)
#   make guitest    scripted GUI scenario (opens a window, saves screenshots)
#   make synctest   two windows on one data file (counter + client, live)
#   make test       unit + guitest + synctest
#   make asan       unit tests with AddressSanitizer + UBSan
#   make valgrind   unit tests under Valgrind
#   make windows    smartqueue.exe with mingw-w64 (cross-compile from Linux)
#   make dist-linux / dist-windows   ready-to-run archives in dist/
#   make clean

CC      ?= gcc
BUILD   ?= build
OPT     ?= -O2
SAN     ?=
CFLAGS   = -std=c99 -D_XOPEN_SOURCE=700 -D_DEFAULT_SOURCE -Wall -Wextra -Werror \
           -pedantic $(OPT) -g $(SAN) -Iinclude -Ilib/include
LDFLAGS  = $(SAN)

ifeq ($(OS),Windows_NT)
    EXE      = .exe
    BIN      = smartqueue.exe
    GUI_LIBS = -Llib/windows -lraylib -lopengl32 -lgdi32 -lwinmm -lpthread -static -mwindows
    LIBS     = -lpthread -static
else
    BIN      = smartqueue
    GUI_LIBS = -Llib/linux -lraylib -lm -lpthread -ldl
    LIBS     = -lm -lpthread
endif

CORE_OBJ = $(BUILD)/ticket.o $(BUILD)/queue.o $(BUILD)/search.o $(BUILD)/avl.o \
           $(BUILD)/db.o $(BUILD)/service.o $(BUILD)/fileio.o $(BUILD)/auth.o \
           $(BUILD)/sha256.o $(BUILD)/compat.o
GUI_OBJ  = $(BUILD)/ui.o $(BUILD)/gui.o $(BUILD)/main.o
TESTS    = $(BUILD)/test_queue$(EXE) $(BUILD)/test_db$(EXE) $(BUILD)/test_fileio$(EXE) \
           $(BUILD)/test_auth$(EXE)

VALGRIND = valgrind --leak-check=full --show-leak-kinds=definite,indirect \
           --errors-for-leak-kinds=definite,indirect --error-exitcode=99 -q

.PHONY: all tests-bin run unit guitest synctest test asan valgrind windows dist-linux dist-windows clean

all: $(BIN)

$(BIN): $(CORE_OBJ) $(GUI_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(GUI_LIBS)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c include/*.h | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/test_%.o: tests/test_%.c tests/test_util.h include/*.h | $(BUILD)
	$(CC) $(CFLAGS) -Itests -c -o $@ $<

$(BUILD)/test_%$(EXE): $(BUILD)/test_%.o $(CORE_OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)

tests-bin: $(TESTS)

run: $(BIN)
	./$(BIN)

unit: $(TESTS)
	$(BUILD)/test_queue$(EXE)
	$(BUILD)/test_db$(EXE)
	$(BUILD)/test_fileio$(EXE)
	$(BUILD)/test_auth$(EXE)

# Drives the real window with tests/gui_scenario.txt (needs a display).
guitest: $(BIN)
	rm -rf $(BUILD)/guitest && mkdir -p $(BUILD)/guitest
	DB_PATH=$(BUILD)/guitest/smartqueue.db LOG_PATH=$(BUILD)/guitest/smartqueue.log \
	  EXPORT_DIR=$(BUILD)/guitest CONFIG_PATH=/dev/null SQ_UI_SCRIPT=tests/gui_scenario.txt \
	  SQ_SCREENSHOT_DIR=$(BUILD)/guitest ./$(BIN)

# Two windows at the same time on one data file: the counter calls the
# client, who must see "C'est votre tour" live (needs a display).
SYNC_ENV = DB_PATH=$(BUILD)/synctest/smartqueue.db LOG_PATH=$(BUILD)/synctest/smartqueue.log \
           EXPORT_DIR=$(BUILD)/synctest CONFIG_PATH=/dev/null SQ_SCREENSHOT_DIR=$(BUILD)/synctest
synctest: $(BIN)
	rm -rf $(BUILD)/synctest && mkdir -p $(BUILD)/synctest
	$(SYNC_ENV) SQ_UI_SCRIPT=tests/sync_service.txt ./$(BIN) & svc=$$!; \
	$(SYNC_ENV) SQ_UI_SCRIPT=tests/sync_client.txt ./$(BIN); cli=$$?; \
	wait $$svc; s=$$?; echo "service window: $$s, client window: $$cli"; \
	test $$s -eq 0 && test $$cli -eq 0

test: unit guitest synctest

asan:
	$(MAKE) BUILD=build-asan OPT=-O1 \
	  SAN="-fsanitize=address,undefined -fno-omit-frame-pointer" unit

valgrind: $(TESTS)
	$(VALGRIND) $(BUILD)/test_queue
	$(VALGRIND) $(BUILD)/test_db
	$(VALGRIND) $(BUILD)/test_fileio
	$(VALGRIND) $(BUILD)/test_auth

# mingw-w64 with POSIX threads (raylib in lib/windows was built with it)
WIN_CC ?= x86_64-w64-mingw32-gcc-posix
windows:
	$(MAKE) CC=$(WIN_CC) OS=Windows_NT BUILD=build-win all tests-bin

# Ready-to-run archives (what the GitHub release contains)
DIST_FILES = assets README.md smartqueue.conf.example lib/RAYLIB_LICENSE
dist-linux: $(BIN)
	rm -rf dist/smartqueue-linux-x86_64 && mkdir -p dist/smartqueue-linux-x86_64
	cp -r $(BIN) $(DIST_FILES) dist/smartqueue-linux-x86_64/
	tar -C dist -czf dist/smartqueue-linux-x86_64.tar.gz smartqueue-linux-x86_64

dist-windows: windows
	rm -rf dist/smartqueue-windows-x86_64 && mkdir -p dist/smartqueue-windows-x86_64
	cp -r smartqueue.exe $(DIST_FILES) dist/smartqueue-windows-x86_64/
	cd dist && zip -qr smartqueue-windows-x86_64.zip smartqueue-windows-x86_64

clean:
	rm -rf build build-asan build-win dist smartqueue smartqueue.exe
