# DeckGlide

A clean-room, ultra-lightweight (**~300–800 KB RAM**) **Desktop Mode controller & on-screen keyboard replacement for the Steam Deck**—giving you dual-trackpad mouse control, pixel-smooth hi-res circular scrolling, real LRA haptics, soft-pull triggers, and a native Steam Deck-style dual-trackpad + Glide Typing keyboard **without keeping Steam running in memory**.

> **Scope:** Built specifically for **Desktop Mode** productivity and everyday desktop navigation. Automatically pauses and yields the controller whenever Steam or Gaming Mode is running.

---

## Why DeckGlide?
In SteamOS Desktop Mode, keeping Steam running solely for trackpad/controller input typically consumes **1.2–1.5 GB of RAM** due to `steamwebhelper` (Chromium). Exiting Steam drops you into basic firmware Lizard Mode with no scrolling, no haptics, and no custom bindings.

**DeckGlide** replaces Steam Input (and optionally the on-screen keyboard) in Desktop Mode with zero external library dependencies—and lives entirely inside your home directory (`~/.local` and `~/.config`) so it **survives reboots and SteamOS updates**.

## Features
* **Apache-2.0 Licensed** — clean-room C++20 implementation.
* **Built-in Native Wayland OSK (`deckglide-osk`, default-on & optional):**
  * **0 MB RAM when closed**, spawns only when toggled via `X` or `Steam + X`.
  * **Pushes windows cleanly above the keyboard** (Wayland `wlr-layer-shell` exclusive zone) so bottom text boxes are never blocked—and **never steals window focus**.
  * **Dual-Trackpad Typing** with glowing thumb cursors, LRA haptic ticks across keys, and matching soft-press clicks.
  * **Glide / Swipe Typing** on the touchscreen with a 10,000-word frequency dictionary, glowing cyan trail, top-3 suggestion bar, and personal wordlist (`~/.config/deckglide/user_words.txt`).
  * **Steam Deck-style on-key controller badges** (`X` Bksp, `Y` Space, `L1` Shift/Caps, `R1` Symbols, `R2` Enter, `View` Move Top/Bottom, `B` Close).
  * **Optional:** Switch to KDE Plasma Keyboard, any custom keyboard, or none via `osk_backend = builtin | plasma | custom | none` in `config.ini` (or install with `./install.sh --no-osk`).
* **Dual Trackpads + Real LRA Haptics:**
  * Right trackpad pointer with micro-jitter filter, smooth acceleration, trackball inertia, 3-stage click-freeze stabilization, soft-press clicks (`rpad_click_force = 0.06`), and real `HIDIOCSFEATURE` LRA haptics.
  * Left trackpad pixel-smooth hi-res scrolling (`REL_WHEEL_HI_RES`) with **Circular** and **Linear** modes.
* **Soft-Pull Triggers (`L2`/`R2`)** for effortless right/left clicking.
* **Steam-Button Chords** (active in both Desktop and Gamepad modes):
  * `Steam` (tap): Application Launcher (`Super`)
  * `Steam + X` (or `X`): Toggle On-Screen Keyboard
  * `Steam + B` (hold 0.8s): `Alt + F4`
  * `Steam + R1`: Screenshot (`PrintScreen`)
  * `Steam + D-Pad / Left Stick Up/Down`: Screen Brightness
  * `Steam + Right Trackpad`: Zoom (`Ctrl + Scroll`) in Desktop Mode, or temporary mouse cursor in Gamepad Mode
* **Desktop ↔ Gamepad Mode Toggle:** Hold `Menu` for 1.2s (double haptic pulse) to switch to a standard virtual Xbox-compatible gamepad for non-Steam games/emulators.
* **Auto-Pause for Steam & Suspend/Resume Safe:** Automatically yields when Steam/Gaming Mode runs, and uses `CLOCK_BOOTTIME` to recover cleanly from sleep.
* **Live Hot-Reload (`inotify` + `SIGHUP`):** Edit `~/.config/deckglide/config.ini` and save—changes apply immediately.

---

## Quick Install (Prebuilt Binary — Recommended)

No `steamos-readonly disable`, `sudo`, or compiler required—SteamOS already grants the `deck` user access to `/dev/hidraw*` and `/dev/uinput`.

Download the latest release from [GitHub Releases](https://github.com/delirious6423/deckglide/releases/latest) and run:
```bash
tar -xzf deckglide-v0.3.0-linux-x86_64.tar.gz
cd deckglide-v0.3.0-linux-x86_64
./install.sh          # Full install (daemon + built-in OSK)
# or: ./install.sh --no-osk   (daemon only)
```

To uninstall cleanly at any time:
```bash
./uninstall.sh
```

---

## Building from Source

Using any container with `g++` (C++20), `make`, `wayland-scanner`, `cairo`, `wayland-protocols`, and `wlr-protocols` (e.g., an Arch Distrobox):
```bash
git clone https://github.com/delirious6423/deckglide.git
cd deckglide
make
./scripts/install.sh
```

---

## Configuration
On first run, DeckGlide creates `~/.config/deckglide/config.ini`. Any edits you save hot-reload automatically:
* **Trackpads:** `rpad_sensitivity`, `rpad_accel`, `rpad_jitter`, `rpad_decay`, `rpad_click_force`, `lpad_click_force`, `lpad_scroll_mode` (`circular` or `linear`), `lpad_scroll_sens`, `lpad_circular_sens`, `natural_scroll`
* **OSK:** `osk_backend` (`builtin`, `plasma`, `custom`, `none`), `osk_height`, `osk_exclusive_zone`, `osk_pad_dpi`, `osk_command`, `osk_close_command`
* **Personal Glide Words:** Add custom words (one per line) to `~/.config/deckglide/user_words.txt`
* **Bindings (`[Bindings]`):** Remap `dpad_up/down/left/right`, `a/b/x/y`, `l1..r5`, `menu`, `options`, `quick_access`, `lpad_press`, `rpad_press` to any `KEY_*`, `BTN_*`, `osk`, `none`, or `cmd:<shell command>`.

---

## License & Attribution
* Licensed under the **Apache License, Version 2.0**—see [LICENSE](LICENSE).
* Includes the 10,000-word English frequency list (`data/words.txt`) derived from [first20hours/google-10000-english](https://github.com/first20hours/google-10000-english) (MIT License).
* This project is an independent open-source project and is not affiliated with or endorsed by Valve Corporation. Steam, Steam Deck, and SteamOS are trademarks of Valve Corporation.
