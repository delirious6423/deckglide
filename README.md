# DeckGlide

A clean-room, ultra-lightweight (**~0.5–0.8 MB PSS / ~2–3 MB RSS**) **Desktop Mode controller & on-screen keyboard replacement for the Steam Deck**—giving you dual-trackpad mouse control, pixel-smooth hi-res circular scrolling, real LRA haptics, soft-pull triggers, and a native Steam Deck-style dual-trackpad + Glide Typing keyboard **without keeping Steam running in memory**.

> **Scope:** Built for **Desktop Mode** productivity and optional **Gamescope Gaming Mode** OSK coexistence (`steam_mode = yield | osk_only | ignore`).

---

## Why DeckGlide?
In SteamOS Desktop Mode, keeping Steam running solely for trackpad/controller input typically consumes **1.2–1.5 GB of RAM** due to `steamwebhelper` (Chromium). Exiting Steam drops you into basic firmware Lizard Mode with no scrolling, no haptics, and no custom bindings.

**DeckGlide** replaces Steam Input (and optionally the on-screen keyboard) in Desktop Mode with zero external library dependencies—and lives entirely inside your home directory (`~/.local` and `~/.config`) so it **survives reboots and SteamOS updates**.

## Features
* **Apache-2.0 Licensed** — clean-room C++20 implementation.
* **Built-in Native Wayland & Gamescope OSK (`deckglide-osk`, default-on & optional):**
  * **0 MB RAM when closed** — spawns via direct `posix_spawn` when toggled with `X` or `Steam + X` (no `/bin/sh` or `pkill` scan), and maps its precompiled 10,000-word dictionary (`words.bin`) read-only via `mmap` (**`12 kB` `RssAnon`**, `14×` faster cold load).
  * **Compact `268 px` Viewport, 3-State Ghost Alpha & Auto-Dock:** Pushes windows cleanly above the keyboard (Wayland `wlr-layer-shell` exclusive zone) without stealing focus, reclaims `92 px` on `1280×800` displays, cycles **Solid → Translucent → Ghost wireframe** (`L3` / `osk_opacity_mode`), auto-docks away from the cursor (`osk_auto_dock`), and clips redraws with zero-`RssAnon` dirty-rect damage.
  * **Dual-Trackpad Typing, Adaptive Hover Filter & Trigger Glide:** Glowing thumb cursors with `PadHoverFilter` jitter suppression, `+3.5 px` Voronoi key hysteresis, full-surface SmartBar trackpad reach, symmetric `osk_pad_overlap = 0.62`, **Trackpad Press-and-Glide**, and friction-free **`L2`/`R2` hold-and-glide** swiping.
  * **iPad-style Split Mode (`Split` key / `osk_split`):** Splits the keyboard into left/right floating panels with a transparent click-through center gap and independent 2-thumb rollover.
  * **Terminal Modifiers, Dual-Role `L1` & Idle Macro SmartBar:** Full `Ctrl`/`Alt`/`Super`/`Shift` modifier support with 4-state `ModLatch` (one-shot tap, hold-chord across multiple letters, double-tap lock), CapsLock LED sync, `Ctrl`/`Alt`/`PgUp`/`PgDn` keys, and clickable idle terminal macro pills in the SmartBar.
  * **Glide / Swipe Typing & Unified SmartBar:** 10,000-word `mmap` frequency dictionary, glowing cyan trail, personal wordlist (`~/.config/deckglide/user_words.txt`), and a unified **SmartBar** displaying blue word/prefix completion pills alongside amber contextual action pills (`keep <word>`, `word` delete via `Ctrl+Backspace`, `undo` last commit).
  * **Smart Typing Helpers:** Phone-style **auto-capitalization** (`osk_auto_capitalize`) with one-key Shift override, **double-tap Space to `. `** (`double_space_period`, `double_space_ms`), **auto-correct on Space** (`auto_correct`) with 26-bit char-mask pruning and instant `keep <word>` undo, and a **3-stage accelerated Backspace** repeat curve.
  * **Steam Deck-style on-key controller badges & back-grip shortcuts:** `X` Backspace (3-stage hold-to-repeat), `Y` Space, `L1` dual-role Shift/Caps, `R1` Symbols, `Menu` Enter, `L2`/`R2` click/hold-to-glide (or Backspace / Enter when unhovered), `View` (`Options`) Move Top/Bottom, `B` Close, plus back grips (`L3` Ghost alpha, `L5` Ctrl, `R4` word-delete, `R5` accept suggestion; `L4` left unbound by default for external dictation tools).
  * **Gamescope Gaming Mode Overlay (`steam_mode = osk_only`):** Zero-build-dependency lazy `dlopen("libxcb.so.1")` `STEAM_OVERLAY` presenter for non-focus-stealing OSK coexistence in Gaming Mode.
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
tar -xzf deckglide-v0.5.0-linux-x86_64.tar.gz
cd deckglide-v0.5.0-linux-x86_64
./install.sh          # Full install (daemon + built-in OSK)
# or: ./install.sh --no-osk   (daemon only)
```

To uninstall cleanly at any time:
```bash
./uninstall.sh
```

---

## Building from Source

Using any container with `g++` (C++20), `make`, `wayland-scanner`, `cairo`, and `wayland-protocols` (e.g., an Arch Distrobox — `wlr-layer-shell-unstable-v1.xml` is vendored in `protocols/` and `libxcb` is loaded lazily at runtime via `dlopen`):
```bash
git clone https://github.com/delirious6423/deckglide.git
cd deckglide
make          # builds build/deckglide, build/deckglide-osk, and build/words.bin
make test     # runs 154 unit & regression assertions
make memcheck # verifies daemon RssAnon <= 1,024 kB
./scripts/install.sh
```

---

## Configuration
On first run, DeckGlide creates `~/.config/deckglide/config.ini`. Any edits you save hot-reload automatically:
* **`[Trackpads]`:** `rpad_sensitivity`, `rpad_accel`, `rpad_jitter`, `rpad_decay`, `rpad_click_force`, `lpad_click_force`, `lpad_scroll_mode` (`circular` or `linear`), `lpad_scroll_sens`, `lpad_circular_sens`, `lpad_decay`, `natural_scroll`
* **`[Sticks]`:** `rstick_speed`, `stick_deadzone`, `trigger_click_threshold`
* **`[Haptics]`:** `haptics_enabled`, `haptics_click_us`, `haptics_move_us`, `haptics_scroll_us`, `haptics_move_step`, `haptics_scroll_step`
* **`[General]`:** `auto_pause_steam`, `steam_mode` (`yield`, `osk_only`, `ignore`), `mode_hold_ms`, `osk_backend` (`builtin`, `plasma`, `custom`, `none`), `osk_height` (default `268`), `osk_opacity_mode` (`0` solid, `1` translucent, `2` wireframe ghost), `osk_auto_dock`, `osk_exclusive_zone`, `osk_split`, `osk_pad_dpi`, `osk_pad_overlap`, `osk_auto_capitalize`, `double_space_period`, `double_space_ms`, `auto_correct`, `osk_command`, `osk_close_command`
* **Personal Glide Words:** Add custom words (one per line; `#` comments and leading/trailing spaces are ignored) to `~/.config/deckglide/user_words.txt`
* **`[Bindings]`:** Remap `dpad_up/down/left/right`, `a/b/x/y`, `l1..r5` (`l4 = none` by default), `menu`, `options`, `quick_access`, `lpad_press`, `rpad_press` to any `KEY_*`, `BTN_*`, `osk`, `none`, or `cmd:<shell command>`.

---

## License & Attribution
* See [CHANGELOG.md](CHANGELOG.md) for full release history.
* Licensed under the **Apache License, Version 2.0**—see [LICENSE](LICENSE).
* Includes the 10,000-word English frequency list (`data/words.txt`) derived from [first20hours/google-10000-english](https://github.com/first20hours/google-10000-english) (MIT License) and the vendored `protocols/wlr-layer-shell-unstable-v1.xml` protocol definition (Copyright © 2017 Drew DeVault)—see [NOTICE](NOTICE).
* This project is an independent open-source project and is not affiliated with or endorsed by Valve Corporation. Steam, Steam Deck, and SteamOS are trademarks of Valve Corporation.
