#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

systemctl --user disable --now deckglide.service 2>/dev/null || true
pkill -x deckglide-osk 2>/dev/null || true
rm -f "$HOME/.config/systemd/user/deckglide.service"
rm -f "$HOME/.local/bin/deckglide" "$HOME/.local/bin/deckglide-osk"
rm -rf "$HOME/.local/share/deckglide"
systemctl --user daemon-reload

echo "DeckGlide removed. (Your config in ~/.config/deckglide was kept; remove manually if desired.)"
