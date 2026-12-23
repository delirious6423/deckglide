#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
INSTALL_OSK=1
INSTALL_VD=1
for arg in "$@"; do
    case "$arg" in
        --no-osk) INSTALL_OSK=0 ;;
        --no-vd-script) INSTALL_VD=0 ;;
        -h|--help)
            echo "Usage: ./install.sh [--no-osk] [--no-vd-script]"
            echo "  --no-osk        Install only the deckglide controller daemon (skip built-in OSK)"
            echo "  --no-vd-script  Skip the KWin virtual-desktop auto-create script"
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            echo "Usage: ./install.sh [--no-osk] [--no-vd-script]" >&2
            exit 1
            ;;
    esac
done

CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
CACHE_HOME="${XDG_CACHE_HOME:-$HOME/.cache}"

mkdir -p "$HOME/.local/bin" "$CONFIG_HOME/systemd/user"

# Locate binaries (works both from release tarball and git repo).
# Prefer release-sibling binaries next to this script over a possibly stale ../build.
BIN_DIR="$SCRIPT_DIR/../build"
if [ -x "$SCRIPT_DIR/deckglide" ]; then
    BIN_DIR="$SCRIPT_DIR"
fi
[ -x "$BIN_DIR/deckglide" ] || { echo "Error: deckglide binary not found/executable in $BIN_DIR (run 'make' first, or the release tarball is incomplete)" >&2; exit 1; }
DATA_DIR="$SCRIPT_DIR"
[ -f "$SCRIPT_DIR/../data/words.txt" ] && DATA_DIR="$SCRIPT_DIR/../data"
SVC_FILE="$SCRIPT_DIR/deckglide.service"
[ -f "$SCRIPT_DIR/../systemd/deckglide.service" ] && SVC_FILE="$SCRIPT_DIR/../systemd/deckglide.service"
BRIGHT_SVC_FILE="$SCRIPT_DIR/deckglide-brightness.service"
[ -f "$SCRIPT_DIR/../systemd/deckglide-brightness.service" ] && BRIGHT_SVC_FILE="$SCRIPT_DIR/../systemd/deckglide-brightness.service"

[ -f "$SVC_FILE" ] || { echo "Error: service file not found: $SVC_FILE" >&2; exit 1; }

cp "$BIN_DIR/deckglide" "$HOME/.local/bin/deckglide.new"
chmod 755 "$HOME/.local/bin/deckglide.new"
mv -f "$HOME/.local/bin/deckglide.new" "$HOME/.local/bin/deckglide"

if [ "$INSTALL_OSK" -eq 1 ]; then
    if [ -x "$BIN_DIR/deckglide-osk" ]; then
        mkdir -p "$DATA_HOME/deckglide"
        cp "$BIN_DIR/deckglide-osk" "$HOME/.local/bin/deckglide-osk.new"
        chmod 755 "$HOME/.local/bin/deckglide-osk.new"
        mv -f "$HOME/.local/bin/deckglide-osk.new" "$HOME/.local/bin/deckglide-osk"
        [ -f "$DATA_DIR/words.txt" ] && cp "$DATA_DIR/words.txt" "$DATA_HOME/deckglide/words.txt"
        if [ -f "$BIN_DIR/words.bin" ]; then
            cp "$BIN_DIR/words.bin" "$DATA_HOME/deckglide/words.bin"
        elif [ -f "$DATA_DIR/words.bin" ]; then
            cp "$DATA_DIR/words.bin" "$DATA_HOME/deckglide/words.bin"
        elif [ -f "$DATA_HOME/deckglide/words.txt" ]; then
            "$HOME/.local/bin/deckglide-osk" --compile-dict \
                "$DATA_HOME/deckglide/words.txt" \
                "$DATA_HOME/deckglide/words.bin" || true
        fi
    else
        echo "Warning: deckglide-osk not found or not executable in $BIN_DIR; removing any previously installed OSK to avoid version skew." >&2
        rm -f "$HOME/.local/bin/deckglide-osk.new" "$HOME/.local/bin/deckglide-osk"
        rm -f "$DATA_HOME/deckglide/words.txt" "$DATA_HOME/deckglide/words.bin"
        rm -f "$CACHE_HOME/deckglide/words.bin"
    fi
else
    # Mirror --no-vd-script: remove stale OSK binary/wordlist on reinstall.
    rm -f "$HOME/.local/bin/deckglide-osk.new" "$HOME/.local/bin/deckglide-osk"
    rm -f "$DATA_HOME/deckglide/words.txt" "$DATA_HOME/deckglide/words.bin"
    rm -f "$CACHE_HOME/deckglide/words.bin"
fi

VD_SRC=""
[ -d "$SCRIPT_DIR/../data/kwin/deckglide-virtual-desktops" ] && VD_SRC="$SCRIPT_DIR/../data/kwin/deckglide-virtual-desktops"
[ -z "$VD_SRC" ] && [ -d "$SCRIPT_DIR/kwin/deckglide-virtual-desktops" ] && VD_SRC="$SCRIPT_DIR/kwin/deckglide-virtual-desktops"

if [ "$INSTALL_VD" -eq 1 ]; then
    if [ -n "$VD_SRC" ]; then
        mkdir -p "$DATA_HOME/kwin/scripts"
        rm -rf "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops.new"
        cp -r "$VD_SRC" "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops.new"
        rm -rf "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops"
        mv "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops.new" "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops"
        if command -v kwriteconfig6 >/dev/null && command -v qdbus6 >/dev/null; then
            # Toggle off/on: reconfigure alone does not reload an already-loaded script.
            kwriteconfig6 --file kwinrc --group Plugins --key deckglide-virtual-desktopsEnabled false 2>/dev/null || true
            qdbus6 org.kde.KWin /KWin org.kde.KWin.reconfigure 2>/dev/null || true
            sleep 1
            kwriteconfig6 --file kwinrc --group Plugins --key deckglide-virtual-desktopsEnabled true 2>/dev/null || true
            qdbus6 org.kde.KWin /KWin org.kde.KWin.reconfigure 2>/dev/null || true
            sleep 1 # script load is async; give KWin a moment before verifying
            # Verify shortcuts actually registered (don't just claim success).
            SHORTCUTS="$(qdbus6 org.kde.kglobalaccel /component/kwin org.kde.kglobalaccel.Component.shortcutNames 2>/dev/null || true)"
            for NAME in "DeckGlide: Next Desktop" "DeckGlide: Previous Desktop" "DeckGlide: Remove Current Desktop"; do
                case "$SHORTCUTS" in
                    *"$NAME"*) ;;
                    *) echo "Warning: KWin shortcut '$NAME' not registered after enabling script; virtual-desktop gestures may fall back." >&2 ;;
                esac
            done
        else
            echo "Warning: kwriteconfig6/qdbus6 not found; KWin script copied but not enabled." >&2
        fi
    else
        echo "Warning: KWin script package not found; disabling/removing any previously installed script (double-tap falls back to plain prev/next)." >&2
        kwriteconfig6 --file kwinrc --group Plugins --key deckglide-virtual-desktopsEnabled false 2>/dev/null || true
        rm -rf "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops"
        rm -rf "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops.new"
        qdbus6 org.kde.KWin /KWin org.kde.KWin.reconfigure 2>/dev/null || true
    fi
else
    kwriteconfig6 --file kwinrc --group Plugins --key deckglide-virtual-desktopsEnabled false 2>/dev/null || true
    rm -rf "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops"
    rm -rf "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops.new"
    qdbus6 org.kde.KWin /KWin org.kde.KWin.reconfigure 2>/dev/null || true
fi

cp "$SVC_FILE" "$CONFIG_HOME/systemd/user/deckglide.service.new"
mv -f "$CONFIG_HOME/systemd/user/deckglide.service.new" "$CONFIG_HOME/systemd/user/deckglide.service"
if [ -f "$BRIGHT_SVC_FILE" ]; then
    cp "$BRIGHT_SVC_FILE" "$CONFIG_HOME/systemd/user/deckglide-brightness.service.new"
    mv -f "$CONFIG_HOME/systemd/user/deckglide-brightness.service.new" "$CONFIG_HOME/systemd/user/deckglide-brightness.service"
fi
systemctl --user daemon-reload || echo "Warning: 'systemctl --user daemon-reload' failed (no user session?); start the service manually with: systemctl --user restart deckglide" >&2
systemctl --user enable deckglide.service || echo "Warning: 'systemctl --user enable deckglide.service' failed; enable it manually if needed." >&2
if [ -f "$CONFIG_HOME/systemd/user/deckglide-brightness.service" ]; then
    systemctl --user enable deckglide-brightness.service || echo "Warning: 'systemctl --user enable deckglide-brightness.service' failed; enable it manually if needed." >&2
fi
systemctl --user restart deckglide.service || echo "Warning: 'systemctl --user restart deckglide.service' failed; start it manually with: systemctl --user start deckglide" >&2

echo "DeckGlide installed and running!"
echo "Config: $CONFIG_HOME/deckglide/config.ini"
if [ "$INSTALL_OSK" -eq 0 ]; then
    echo "Tip: Set 'osk_backend = plasma' or 'osk_backend = none' in config.ini."
fi
