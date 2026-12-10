CXX       ?= g++
CC        ?= gcc
CXXFLAGS  ?= -std=c++20 -O2 -Wall -Wextra -pthread -static-libstdc++ -static-libgcc
CFLAGS    ?= -O2 -Wall
TARGET    := build/deckglide
OSK_BIN   := build/deckglide-osk
SRCS      := src/main.cpp
HDRS      := src/keycodes.hpp src/config.hpp src/steam_watch.hpp src/uinput_device.hpp src/hid_deck.hpp src/osk_ipc.hpp src/pad_tracker.hpp src/brightness.hpp src/double_tap.hpp

WLR_LAYER_XML ?= /usr/share/wlr-protocols/unstable/wlr-layer-shell-unstable-v1.xml
XDG_SHELL_XML ?= /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
GEN_DIR       := build/proto
LAYER_H       := $(GEN_DIR)/wlr-layer-shell-unstable-v1-client-protocol.h
LAYER_C       := $(GEN_DIR)/wlr-layer-shell-unstable-v1-client-protocol.c
XDG_H         := $(GEN_DIR)/xdg-shell-client-protocol.h
XDG_C         := $(GEN_DIR)/xdg-shell-client-protocol.c

OSK_CFLAGS := $(shell pkg-config --cflags wayland-client cairo)
OSK_LIBS   := $(shell pkg-config --libs wayland-client cairo)

.PHONY: all clean install test memcheck

all: $(TARGET) $(OSK_BIN)

$(TARGET): $(SRCS) $(HDRS)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(SRCS) -o $(TARGET)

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

$(OSK_BIN): src/osk/main.cpp src/osk/layout.hpp src/osk/glide.hpp src/osk/smart_bar.hpp src/osk_ipc.hpp src/config.hpp src/keycodes.hpp $(LAYER_H) $(LAYER_C) $(XDG_H) $(XDG_C)
	@mkdir -p build
	$(CC) $(CFLAGS) -I$(GEN_DIR) -c $(XDG_C) -o $(GEN_DIR)/xdg-shell.o
	$(CC) $(CFLAGS) -I$(GEN_DIR) -c $(LAYER_C) -o $(GEN_DIR)/wlr-layer-shell.o
	$(CXX) $(CXXFLAGS) -I$(GEN_DIR) $(OSK_CFLAGS) src/osk/main.cpp $(GEN_DIR)/xdg-shell.o $(GEN_DIR)/wlr-layer-shell.o $(OSK_LIBS) -o $(OSK_BIN)

install: $(TARGET) $(OSK_BIN)
	@mkdir -p "$(HOME)/.local/bin" "$(HOME)/.local/share/deckglide" "$(HOME)/.config/systemd/user"
	cp $(TARGET) "$(HOME)/.local/bin/deckglide.new"
	chmod 755 "$(HOME)/.local/bin/deckglide.new"
	mv -f "$(HOME)/.local/bin/deckglide.new" "$(HOME)/.local/bin/deckglide"
	cp $(OSK_BIN) "$(HOME)/.local/bin/deckglide-osk.new"
	chmod 755 "$(HOME)/.local/bin/deckglide-osk.new"
	mv -f "$(HOME)/.local/bin/deckglide-osk.new" "$(HOME)/.local/bin/deckglide-osk"
	cp data/words.txt "$(HOME)/.local/share/deckglide/words.txt"
	cp systemd/deckglide.service "$(HOME)/.config/systemd/user/deckglide.service"
	@if [ -d data/kwin/deckglide-virtual-desktops ]; then \
		set -e; \
		mkdir -p "$(HOME)/.local/share/kwin/scripts"; \
		rm -rf "$(HOME)/.local/share/kwin/scripts/deckglide-virtual-desktops.new"; \
		cp -r data/kwin/deckglide-virtual-desktops "$(HOME)/.local/share/kwin/scripts/deckglide-virtual-desktops.new"; \
		rm -rf "$(HOME)/.local/share/kwin/scripts/deckglide-virtual-desktops"; \
		mv "$(HOME)/.local/share/kwin/scripts/deckglide-virtual-desktops.new" "$(HOME)/.local/share/kwin/scripts/deckglide-virtual-desktops"; \
		kwriteconfig6 --file kwinrc --group Plugins --key deckglide-virtual-desktopsEnabled false 2>/dev/null || true; \
		qdbus6 org.kde.KWin /KWin org.kde.KWin.reconfigure 2>/dev/null || true; \
		sleep 1; \
		kwriteconfig6 --file kwinrc --group Plugins --key deckglide-virtual-desktopsEnabled true 2>/dev/null || true; \
		qdbus6 org.kde.KWin /KWin org.kde.KWin.reconfigure 2>/dev/null || true; \
	else \
		echo "Warning: data/kwin/deckglide-virtual-desktops not found; skipping KWin script." >&2; \
	fi

TEST_BIN  := build/test_deckglide
TEST_SRCS := tests/test_deckglide.cpp

test: $(TEST_BIN)
	./$(TEST_BIN)

$(TEST_BIN): $(TEST_SRCS) src/pad_tracker.hpp src/config.hpp src/keycodes.hpp src/osk_ipc.hpp src/osk/glide.hpp src/osk/layout.hpp src/osk/smart_bar.hpp src/brightness.hpp src/double_tap.hpp
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(TEST_SRCS) -o $(TEST_BIN)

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
	rm -rf build
