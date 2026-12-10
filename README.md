# DeckGlide

A clean-room, ultra-lightweight (**~0.5–0.8 MB PSS / ~2–3 MB RSS**) **Desktop Mode controller & on-screen keyboard replacement for the Steam Deck**—giving you dual-trackpad mouse control, pixel-smooth hi-res circular scrolling, real LRA haptics, soft-pull triggers, and a native Steam Deck-style dual-trackpad + Glide Typing keyboard **without keeping Steam running in memory**.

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
  * **Dual-Trackpad Typing & Trackpad Press-and-Glide:** Glowing thumb cursors, LRA haptic ticks across keys, matching soft-press clicks, and **Trackpad Press-and-Glide** (short click = key tap, press-and-drag across keys = glide word).
  * **iPad-style Split Mode (`Split` key / `osk_split`):** Splits the keyboard into left/right floating panels with a transparent click-through center gap and independent 2-thumb rollover.
  * **Glide / Swipe Typing & Unified SmartBar:** 10,000-word frequency dictionary, glowing cyan trail, personal wordlist (`~/.config/deckglide/user_words.txt`), and a unified **SmartBar** displaying blue word/prefix completion pills alongside amber contextual action pills (`keep <word>`, `word` delete via `Ctrl+Backspace`, `undo` last commit).
  * **Smart Typing Helpers:** Phone-style **auto-capitalization** (`osk_auto_capitalize`) with one-key Shift override, **double-tap Space to `. `** (`double_space_period`, `double_space_ms`), and **auto-correct on Space** (`auto_correct`) with instant `keep <word>` undo.
  * **Steam Deck-style on-key controller badges & shortcuts:** `X` Backspace (hold-to-repeat), `Y` Space, `L1` Shift/Caps, `R1` Symbols, `Menu` Enter, `L2`/`R2` dual behavior (clicks hovered trackpad key when pad is touched, or Backspace / Enter when unhovered), `View` (`Options`) Move Top/Bottom, `B` Close.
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
* **Virtual Desktops via Double-Tap (`desktop_double_tap`, on by default):** In Desktop Mode, clean double-tap `L1` = previous desktop, clean double-tap `R1` = next desktop. "Next" on the last desktop auto-creates a new one (up to 10, then wraps); previous wraps to last. Only clean taps count — any other button/pad/stick input during the hold marks the tap dirty, so Ctrl+click, Ctrl+C and Alt+Tab never switch desktops. Holding `L1`+`R1` together for 0.8s deletes the current desktop if it is empty (refused when occupied or when it is the only desktop). Requires the bundled KWin script (installed by default; `./install.sh --no-vd-script` opts out and double-tap then falls back to plain prev/next). Set `desktop_double_tap = false` to disable; `desktop_double_tap_ms` (150–600, default 300) tunes the window.
* **Brightness Memory (`brightness_remember`, on by default):** Remembers your last screen brightness across reboots, suspend/resume, and Steam/Gaming Mode transitions (including changes made in Gaming Mode), restoring it shortly after startup. Saved to `~/.local/state/deckglide/brightness`. Set `brightness_remember = false` to disable.
* **Auto-Pause for Steam & Suspend/Resume Safe:** Automatically yields when Steam/Gaming Mode runs, and uses `CLOCK_BOOTTIME` to recover cleanly from sleep.
* **Live Hot-Reload (`inotify` + `SIGHUP`):** Edit `~/.config/deckglide/config.ini` and save—changes apply immediately.

---

## Quick Install (Prebuilt Binary — Recommended)

No `steamos-readonly disable`, `sudo`, or compiler required—SteamOS already grants the `deck` user access to `/dev/hidraw*` and `/dev/uinput`.

Download the latest release from [GitHub Releases](https://github.com/delirious6423/deckglide/releases/latest) and run:
```bash
tar -xzf deckglide-v0.4.0-linux-x86_64.tar.gz
cd deckglide-v0.4.0-linux-x86_64
./install.sh          # Full install (daemon + built-in OSK + KWin virtual-desktop script)
# or: ./install.sh --no-osk   (daemon only)
# or: ./install.sh --no-vd-script   (skip the KWin virtual-desktop script)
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
make test
make memcheck
./scripts/install.sh
```

---

## Configuration
On first run, DeckGlide creates `~/.config/deckglide/config.ini`. Any edits you save hot-reload automatically:
* **`[Trackpads]`:** `rpad_sensitivity`, `rpad_accel`, `rpad_jitter`, `rpad_decay`, `rpad_click_force`, `lpad_click_force`, `lpad_scroll_mode` (`circular` or `linear`), `lpad_scroll_sens`, `lpad_circular_sens`, `lpad_decay`, `natural_scroll`
* **`[Sticks]`:** `rstick_speed`, `stick_deadzone`, `trigger_click_threshold`
* **`[Haptics]`:** `haptics_enabled`, `haptics_click_us`, `haptics_move_us`, `haptics_scroll_us`, `haptics_move_step`, `haptics_scroll_step`
* **`[General]`:** `auto_pause_steam`, `mode_hold_ms`, `osk_backend` (`builtin`, `plasma`, `custom`, `none`), `osk_height`, `osk_exclusive_zone`, `osk_split`, `osk_pad_dpi`, `osk_auto_capitalize`, `double_space_period`, `double_space_ms`, `auto_correct`, `osk_command`, `osk_close_command`, `brightness_remember`, `desktop_double_tap`, `desktop_double_tap_ms`
* **Personal Glide Words:** Add custom words (one per line; `#` comments and leading/trailing spaces are ignored) to `~/.config/deckglide/user_words.txt`
* **`[Bindings]`:** Remap `dpad_up/down/left/right`, `a/b/x/y`, `l1..r5`, `menu`, `options`, `quick_access`, `lpad_press`, `rpad_press` to any `KEY_*`, `BTN_*`, `osk`, `none`, or `cmd:<shell command>`. Defaults match stock SteamOS Desktop Mode back controls (`l5` = Super, `r4` = Page Up, etc.). Changed defaults do **not** migrate existing `config.ini` files — existing users who want the new stock back-button defaults should paste these six lines into the `[Bindings]` section of `~/.config/deckglide/config.ini`:
  ```
  l3 = none
  r3 = BTN_LEFT
  l4 = KEY_LEFTSHIFT
  r4 = KEY_PAGEUP
  l5 = KEY_LEFTMETA
  r5 = KEY_PAGEDOWN
  ```

---

## License & Attribution
* Licensed under the **Apache License, Version 2.0**—see [LICENSE](LICENSE).
* Includes the 10,000-word English frequency list (`data/words.txt`) derived from [first20hours/google-10000-english](https://github.com/first20hours/google-10000-english) (MIT License).
* This project is an independent open-source project and is not affiliated with or endorsed by Valve Corporation. Steam, Steam Deck, and SteamOS are trademarks of Valve Corporation.
