#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

systemctl --user disable --now deckglide.service 2>/dev/null || true
systemctl --user disable --now deckglide-brightness.service 2>/dev/null || true
pkill -x deckglide 2>/dev/null || true
pkill -x deckglide-osk 2>/dev/null || true
CONFIG_HOME="${XDG_CONFIG_HOME:-$HOME/.config}"
DATA_HOME="${XDG_DATA_HOME:-$HOME/.local/share}"
CACHE_HOME="${XDG_CACHE_HOME:-$HOME/.cache}"
rm -f "$CONFIG_HOME/systemd/user/deckglide.service" "$CONFIG_HOME/systemd/user/deckglide-brightness.service"
rm -f "$HOME/.local/bin/deckglide" "$HOME/.local/bin/deckglide-osk"
rm -f "$HOME/.local/bin/deckglide.new" "$HOME/.local/bin/deckglide-osk.new" "$CONFIG_HOME/systemd/user/deckglide.service.new" "$CONFIG_HOME/systemd/user/deckglide-brightness.service.new"
rm -rf "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops.new"
rm -rf "$DATA_HOME/deckglide"
rm -f "$CACHE_HOME/deckglide/words.bin"
rmdir "$CACHE_HOME/deckglide" 2>/dev/null || true
rm -rf "${XDG_STATE_HOME:-$HOME/.local/state}/deckglide"
kwriteconfig6 --file kwinrc --group Plugins --key deckglide-virtual-desktopsEnabled --delete 2>/dev/null || true
rm -rf "$DATA_HOME/kwin/scripts/deckglide-virtual-desktops"
qdbus6 org.kde.KWin /KWin org.kde.KWin.reconfigure 2>/dev/null || true
systemctl --user daemon-reload 2>/dev/null || true

echo "DeckGlide removed. (Your config in $CONFIG_HOME/deckglide was kept; remove manually if desired.)"
