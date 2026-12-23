CXX       ?= g++
CC        ?= gcc
STRIP     ?= strip
CXXFLAGS  ?= -std=c++20 -O2 -Wall -Wextra -pthread -ffunction-sections -fdata-sections -flto=auto -static-libstdc++ -static-libgcc
LDFLAGS   ?= -Wl,--gc-sections
CFLAGS    ?= -O2 -Wall
TARGET    := build/deckglide
OSK_BIN   := build/deckglide-osk
WORDS_BIN := build/words.bin
SRCS      := src/main.cpp
HDRS      := src/keycodes.hpp src/config.hpp src/dbus_client.hpp src/steam_watch.hpp src/uinput_device.hpp src/hid_deck.hpp src/osk_ipc.hpp src/pad_tracker.hpp src/brightness.hpp src/double_tap.hpp

SYS_WLR_XML   := /usr/share/wlr-protocols/unstable/wlr-layer-shell-unstable-v1.xml
SYS_XDG_XML   := /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
WLR_LAYER_XML ?= $(shell [ -f $(SYS_WLR_XML) ] && echo $(SYS_WLR_XML) || echo protocols/wlr-layer-shell-unstable-v1.xml)
XDG_SHELL_XML ?= $(shell [ -f $(SYS_XDG_XML) ] && echo $(SYS_XDG_XML) || echo protocols/xdg-shell.xml)
GEN_DIR       := build/proto
LAYER_H       := $(GEN_DIR)/wlr-layer-shell-unstable-v1-client-protocol.h
LAYER_C       := $(GEN_DIR)/wlr-layer-shell-unstable-v1-client-protocol.c
XDG_H         := $(GEN_DIR)/xdg-shell-client-protocol.h
XDG_C         := $(GEN_DIR)/xdg-shell-client-protocol.c

OSK_CFLAGS := $(shell pkg-config --cflags wayland-client cairo)
OSK_LIBS   := $(shell pkg-config --libs wayland-client cairo)

VERSION := $(shell sed -n 's/.*kDeckGlideVersion = "\([^"]*\)".*/\1/p' src/config.hpp | head -1)

.PHONY: all clean install dist test memcheck

all: $(TARGET) $(OSK_BIN) $(WORDS_BIN)

$(TARGET): $(SRCS) $(HDRS)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $(SRCS) -ldl -o $(TARGET)
	@command -v $(STRIP) >/dev/null 2>&1 && $(STRIP) --strip-unneeded $(TARGET) || true

$(LAYER_H): $(WLR_LAYER_XML)
	@mkdir -p $(GEN_DIR)
	wayland-scanner client-header $< $@

$(LAYER_C): $(WLR_LAYER_XML)
	@mkdir -p $(GEN_DIR)
	wayland-scanner private-code $< $@

$(XDG_H): $(XDG_SHELL_XML)
	@mkdir -p $(GEN_DIR)
	wayland-scanner client-header $< $@

$(XDG_C): $(XDG_SHELL_XML)
	@mkdir -p $(GEN_DIR)
	wayland-scanner private-code $< $@

$(OSK_BIN): src/osk/main.cpp src/osk/layout.hpp src/osk/glide.hpp src/osk/smart_bar.hpp src/osk/mod_state.hpp src/osk/pad_filter.hpp src/osk/repeat_curve.hpp src/osk/gamescope_x11.hpp src/osk/cmd_queue.hpp src/osk_ipc.hpp src/config.hpp src/keycodes.hpp $(LAYER_H) $(LAYER_C) $(XDG_H) $(XDG_C)
	@mkdir -p build
	$(CC) $(CFLAGS) -I$(GEN_DIR) -c $(XDG_C) -o $(GEN_DIR)/xdg-shell.o
	$(CC) $(CFLAGS) -I$(GEN_DIR) -c $(LAYER_C) -o $(GEN_DIR)/wlr-layer-shell.o
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -I$(GEN_DIR) $(OSK_CFLAGS) src/osk/main.cpp $(GEN_DIR)/xdg-shell.o $(GEN_DIR)/wlr-layer-shell.o $(OSK_LIBS) -ldl -o $(OSK_BIN)
	@command -v $(STRIP) >/dev/null 2>&1 && $(STRIP) --strip-unneeded $(OSK_BIN) || true

$(WORDS_BIN): $(OSK_BIN) data/words.txt
	./$(OSK_BIN) --compile-dict data/words.txt $(WORDS_BIN)

install: $(TARGET) $(OSK_BIN) $(WORDS_BIN)
	./scripts/install.sh

dist: $(TARGET) $(OSK_BIN) $(WORDS_BIN)
	@test -n "$(VERSION)" || { echo "dist: VERSION empty — sed failed to read kDeckGlideVersion from src/config.hpp" >&2; exit 1; }
	@set -eu; \
	STAGE=dist/deckglide-v$(VERSION)-linux-x86_64; \
	rm -rf $$STAGE; \
	mkdir -p $$STAGE/kwin dist; \
	cp $(TARGET) $$STAGE/deckglide; \
	cp $(OSK_BIN) $$STAGE/deckglide-osk; \
	cp $(WORDS_BIN) $$STAGE/words.bin; \
	cp systemd/deckglide.service $$STAGE/deckglide.service; \
	cp systemd/deckglide-brightness.service $$STAGE/deckglide-brightness.service; \
	cp data/words.txt $$STAGE/words.txt; \
	cp -r data/kwin/deckglide-virtual-desktops $$STAGE/kwin/; \
	cp scripts/install.sh scripts/uninstall.sh $$STAGE/; \
	cp LICENSE NOTICE README.md CHANGELOG.md $$STAGE/; \
	for f in deckglide deckglide-osk words.bin deckglide.service deckglide-brightness.service words.txt install.sh uninstall.sh LICENSE NOTICE README.md CHANGELOG.md \
	         kwin/deckglide-virtual-desktops/contents/code/main.js \
	         kwin/deckglide-virtual-desktops/metadata.json; do \
		test -f $$STAGE/$$f || { echo "dist: missing $$STAGE/$$f" >&2; exit 1; }; \
	done; \
	for f in deckglide deckglide-osk install.sh uninstall.sh; do \
		test -x $$STAGE/$$f || { echo "dist: not executable $$STAGE/$$f" >&2; exit 1; }; \
	done; \
	tar -czf dist/deckglide-v$(VERSION)-linux-x86_64.tar.gz -C dist deckglide-v$(VERSION)-linux-x86_64; \
	rm -rf $$STAGE; \
	echo "dist: built dist/deckglide-v$(VERSION)-linux-x86_64.tar.gz"

TEST_BIN  := build/test_deckglide
TEST_SRCS := tests/test_deckglide.cpp

test: $(TEST_BIN)
	./$(TEST_BIN)
	@grep -q "deckglide-v$(VERSION)-linux-x86_64.tar.gz" README.md || { echo "test: README tarball name does not match kDeckGlideVersion ($(VERSION))" >&2; exit 1; }
	@head_v=$$(sed -n 's/^## \[v\([^]]*\)\].*/\1/p' CHANGELOG.md | head -1); \
	if [ "$$head_v" != "$(VERSION)" ]; then echo "test: CHANGELOG top version ($$head_v) != kDeckGlideVersion ($(VERSION))" >&2; exit 1; fi

$(TEST_BIN): $(TEST_SRCS) src/pad_tracker.hpp src/config.hpp src/keycodes.hpp src/osk_ipc.hpp src/osk/glide.hpp src/osk/layout.hpp src/osk/smart_bar.hpp src/osk/mod_state.hpp src/osk/pad_filter.hpp src/osk/repeat_curve.hpp src/osk/gamescope_x11.hpp src/osk/cmd_queue.hpp src/brightness.hpp src/dbus_client.hpp src/double_tap.hpp src/steam_watch.hpp src/uinput_device.hpp
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $(TEST_SRCS) -ldl -o $(TEST_BIN)

memcheck: $(TARGET)
	@set -eu; \
	TMPDIR=$$(mktemp -d); \
	PID=""; \
	trap '[ -n "$$PID" ] && kill $$PID 2>/dev/null || true; [ -n "$$PID" ] && wait $$PID 2>/dev/null || true; rm -rf "$$TMPDIR"' EXIT; \
	HOME="$$TMPDIR" XDG_RUNTIME_DIR="$$TMPDIR" ./$(TARGET) >/dev/null 2>&1 & \
	PID=$$!; \
	sleep 0.6; \
	if [ ! -d /proc/$$PID ]; then echo "[memcheck] FAIL: daemon exited early" >&2; exit 1; fi; \
	RSS=$$(awk '/^VmRSS:/ {print $$2}' /proc/$$PID/status); \
	ANON=$$(awk '/^RssAnon:/ {print $$2}' /proc/$$PID/status); \
	PSS=$$(awk '/^Pss:/ {print $$2}' /proc/$$PID/smaps_rollup 2>/dev/null || echo "N/A"); \
	kill $$PID 2>/dev/null || true; \
	wait $$PID 2>/dev/null || true; \
	PID=""; \
	echo "[memcheck] deckglide: VmRSS=$${RSS} kB, RssAnon=$${ANON} kB, Pss=$${PSS} kB"; \
	if [ "$${ANON}" -gt 1024 ] || [ "$${RSS}" -gt 4096 ]; then \
		echo "[memcheck] FAIL: memory budget exceeded (limit: RssAnon<=1024 kB, VmRSS<=4096 kB)" >&2; \
		exit 1; \
	fi

clean:
	rm -rf build dist
