#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

systemctl --user disable --now deckglide.service 2>/dev/null || true
pkill -x deckglide 2>/dev/null || true
pkill -x deckglide-osk 2>/dev/null || true
rm -f "$HOME/.config/systemd/user/deckglide.service"
rm -f "$HOME/.local/bin/deckglide" "$HOME/.local/bin/deckglide-osk"
rm -f "$HOME/.local/bin/deckglide.new" "$HOME/.local/bin/deckglide-osk.new" "$HOME/.config/systemd/user/deckglide.service.new"
rm -rf "$HOME/.local/share/kwin/scripts/deckglide-virtual-desktops.new"
rm -rf "$HOME/.local/share/deckglide"
rm -f "$HOME/.cache/deckglide/words.bin"
rm -rf "${XDG_STATE_HOME:-$HOME/.local/state}/deckglide"
kwriteconfig6 --file kwinrc --group Plugins --key deckglide-virtual-desktopsEnabled --delete 2>/dev/null || true
rm -rf "$HOME/.local/share/kwin/scripts/deckglide-virtual-desktops"
qdbus6 org.kde.KWin /KWin org.kde.KWin.reconfigure 2>/dev/null || true
systemctl --user daemon-reload 2>/dev/null || true

echo "DeckGlide removed. (Your config in ~/.config/deckglide was kept; remove manually if desired.)"
