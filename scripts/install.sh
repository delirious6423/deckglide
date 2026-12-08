#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
INSTALL_OSK=1
for arg in "$@"; do
    case "$arg" in
        --no-osk) INSTALL_OSK=0 ;;
        -h|--help)
            echo "Usage: ./install.sh [--no-osk]"
            echo "  --no-osk   Install only the deckglide controller daemon (skip built-in OSK)"
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            echo "Usage: ./install.sh [--no-osk]" >&2
            exit 1
            ;;
    esac
done

mkdir -p "$HOME/.local/bin" "$HOME/.config/systemd/user"

# Locate binaries (works both from release tarball and git repo)
BIN_DIR="$SCRIPT_DIR"
[ -x "$SCRIPT_DIR/../build/deckglide" ] && BIN_DIR="$SCRIPT_DIR/../build"
DATA_DIR="$SCRIPT_DIR"
[ -f "$SCRIPT_DIR/../data/words.txt" ] && DATA_DIR="$SCRIPT_DIR/../data"
SVC_FILE="$SCRIPT_DIR/deckglide.service"
[ -f "$SCRIPT_DIR/../systemd/deckglide.service" ] && SVC_FILE="$SCRIPT_DIR/../systemd/deckglide.service"

cp "$BIN_DIR/deckglide" "$HOME/.local/bin/deckglide.new"
chmod 755 "$HOME/.local/bin/deckglide.new"
mv -f "$HOME/.local/bin/deckglide.new" "$HOME/.local/bin/deckglide"

if [ "$INSTALL_OSK" -eq 1 ]; then
    if [ -x "$BIN_DIR/deckglide-osk" ]; then
        mkdir -p "$HOME/.local/share/deckglide"
        cp "$BIN_DIR/deckglide-osk" "$HOME/.local/bin/deckglide-osk.new"
        chmod 755 "$HOME/.local/bin/deckglide-osk.new"
        mv -f "$HOME/.local/bin/deckglide-osk.new" "$HOME/.local/bin/deckglide-osk"
        [ -f "$DATA_DIR/words.txt" ] && cp "$DATA_DIR/words.txt" "$HOME/.local/share/deckglide/words.txt"
        if [ -f "$BIN_DIR/words.bin" ]; then
            cp "$BIN_DIR/words.bin" "$HOME/.local/share/deckglide/words.bin"
        elif [ -f "$DATA_DIR/words.bin" ]; then
            cp "$DATA_DIR/words.bin" "$HOME/.local/share/deckglide/words.bin"
        elif [ -f "$HOME/.local/share/deckglide/words.txt" ]; then
            "$HOME/.local/bin/deckglide-osk" --compile-dict \
                "$HOME/.local/share/deckglide/words.txt" \
                "$HOME/.local/share/deckglide/words.bin" || true
        fi
    else
        echo "Warning: deckglide-osk not found or not executable in $BIN_DIR; skipping OSK install." >&2
    fi
fi

cp "$SVC_FILE" "$HOME/.config/systemd/user/deckglide.service"
systemctl --user daemon-reload
systemctl --user enable deckglide.service
systemctl --user restart deckglide.service

echo "DeckGlide installed and running!"
echo "Config: $HOME/.config/deckglide/config.ini"
if [ "$INSTALL_OSK" -eq 0 ]; then
    echo "Tip: Set 'osk_backend = plasma' or 'osk_backend = none' in config.ini."
fi
