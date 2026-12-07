CXX      ?= g++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -pthread -static-libstdc++ -static-libgcc
TARGET   := build/deckglide
SRCS     := src/main.cpp
HDRS     := src/keycodes.hpp src/config.hpp src/steam_watch.hpp src/uinput_device.hpp src/hid_deck.hpp

.PHONY: all clean install

all: $(TARGET)

$(TARGET): $(SRCS) $(HDRS)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(SRCS) -o $(TARGET)

install: $(TARGET)
	@mkdir -p $(HOME)/.local/bin $(HOME)/.config/systemd/user
	cp $(TARGET) $(HOME)/.local/bin/deckglide.new
	chmod 755 $(HOME)/.local/bin/deckglide.new
	mv -f $(HOME)/.local/bin/deckglide.new $(HOME)/.local/bin/deckglide
	cp systemd/deckglide.service $(HOME)/.config/systemd/user/deckglide.service

clean:
	rm -rf build
