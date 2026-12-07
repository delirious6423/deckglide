# DeckGlide

A clean-room, ultra-lightweight (**~300 KB RAM**) **Desktop Mode controller replacement for the Steam Deck**—giving you dual-trackpad mouse control, pixel-smooth hi-res circular scrolling, real LRA haptics, soft-pull triggers, and desktop shortcuts **without keeping Steam running in memory**.

> **Scope:** Built specifically for **Desktop Mode** productivity and everyday desktop navigation. Automatically pauses and yields the controller whenever Steam or Gaming Mode is running.

---

## Why DeckGlide?
In SteamOS Desktop Mode, keeping Steam running solely for trackpad/controller input typically consumes **1.2–1.5 GB of RAM** due to `steamwebhelper` (Chromium). Exiting Steam drops you into basic firmware Lizard Mode with no scrolling, no haptics, and no custom bindings.

**DeckGlide** replaces Steam Input in Desktop Mode in **~300 KB of RAM** with zero external library dependencies—and lives entirely inside your home directory (`~/.local` and `~/.config`) so it **survives reboots and SteamOS updates**.

## Features
* **Apache-2.0 Licensed** — clean-room C++20 implementation, zero external dependencies.
* **Dual Trackpads + Real LRA Haptics:**
  * Right trackpad pointer with micro-jitter filter, smooth acceleration, trackball inertia, 3-stage click-freeze stabilization (no cursor drift on press), configurable soft-press click force, and crisp LRA haptics.
  * Left trackpad pixel-smooth hi-res scrolling (`REL_WHEEL_HI_RES`) with **Circular** and **Linear** scroll modes.
* **Soft-Pull Triggers (`L2`/`R2`)** for effortless right/left clicking.
* **Steam-Button Chords** (active in both Desktop and Gamepad modes):
  * `Steam` (tap): Application Launcher (`Super`)
  * `Steam + X` (or `X`): Toggle KDE Plasma Virtual Keyboard (stays hidden on text boxes unless explicitly toggled)
  * `Steam + B` (hold 0.8s): `Alt + F4`
  * `Steam + R1`: Screenshot (`PrintScreen`)
  * `Steam + D-Pad / Left Stick Up/Down`: Screen Brightness
  * `Steam + Right Trackpad`: Zoom (`Ctrl + Scroll`) in Desktop Mode, or temporary mouse cursor in Gamepad Mode
* **Desktop ↔ Gamepad Mode Toggle:** Hold `Menu` for 1.2s (double haptic pulse) to switch to a standard virtual Xbox-compatible gamepad for non-Steam games/emulators.
* **Auto-Pause for Steam:** Automatically pauses and releases the controller whenever Steam or Gaming Mode runs, and resumes cleanly when Steam exits.
* **Suspend/Resume Safe:** Uses `CLOCK_BOOTTIME` to detect sleep/wake and immediately re-suppress Lizard Mode.
* **Live Hot-Reload (`inotify` + `SIGHUP`):** Edit `~/.config/deckglide/config.ini` and save—changes apply immediately without restarting.

---

## Default Bindings (Desktop Mode)

| Input | Action |
| :--- | :--- |
| **Right Trackpad** | Mouse pointer (trackball inertia + 3-stage click-freeze + haptics) |
| **Right Trackpad Press / R2** | Left Mouse Click |
| **Left Trackpad** | Circular Hi-Res Scroll Wheel (or Linear in `config.ini`) + haptics |
| **Left Trackpad Press / R3** | Middle Mouse Click |
| **L2 / Quick Access (`...`)** | Right Mouse Click |
| **Right Stick** | Secondary smooth mouse pointer |
| **Left Stick & D-Pad** | Arrow Keys |
| **A / B / X / Y** | Enter / Escape / Virtual Keyboard / Space |
| **L1 / R1 / L3** | Left Ctrl / Left Alt / Left Shift |
| **Options / Menu** | Tab / Escape (Hold `Menu` 1.2s: Desktop ↔ Gamepad Mode) |
| **L4 / R4 / L5 / R5** | Unbound / Browser Forward / Page Up / Page Down |

---

## Quick Install (Prebuilt Binary — Recommended)

No `steamos-readonly disable`, `sudo`, or compiler required—SteamOS already grants the `deck` user access to `/dev/hidraw*` and `/dev/uinput`.

Download the latest release from [GitHub Releases](https://github.com/delirious6423/deckglide/releases/latest) and run:
```bash
tar -xzf deckglide-v0.2.1-linux-x86_64.tar.gz
cd deckglide-v0.2.1-linux-x86_64
./install.sh
```

---

## Building from Source

Using any container with `g++` (C++20) and `make` (e.g., an Arch/Ubuntu Distrobox container) or directly on standard Linux:
```bash
git clone https://github.com/delirious6423/deckglide.git
cd deckglide
make
```

### 2. Install & Enable Auto-Start
```bash
make install
systemctl --user daemon-reload
systemctl --user enable --now deckglide.service
```

### 3. Optional: Enable KDE Plasma Virtual Keyboard
If you want `X` / `Steam + X` to toggle KDE's built-in on-screen keyboard, select **Plasma Keyboard** once in **System Settings → Virtual Keyboard**. DeckGlide automatically sets KWin's keyboard mode to `0` (`Never` auto-popup) so it only appears when you press `X` or `Steam + X`.

---

## Configuration
On first run, DeckGlide creates `~/.config/deckglide/config.ini`. Any edits you save hot-reload automatically:
* `rpad_sensitivity`, `rpad_accel`, `rpad_jitter`, `rpad_decay`, `rpad_click_force`
* `lpad_scroll_mode` (`circular` or `linear`), `lpad_scroll_sens`, `lpad_circular_sens`, `lpad_decay`, `natural_scroll`
* `trigger_click_threshold`, `rstick_speed`, `stick_deadzone`
* `haptics_enabled`, `haptics_click_us`, `haptics_move_us`, `haptics_scroll_us`
* `auto_pause_steam`, `osk_command`, and `[Bindings]` (`KEY_*`, `BTN_*`, `osk`, `none`, or `cmd:<shell command>`)

Check status or live logs anytime:
```bash
systemctl --user status deckglide
journalctl --user -u deckglide -f
```

---

## License & Disclaimer
Licensed under the **Apache License, Version 2.0**—see [LICENSE](LICENSE).

This project is an independent open-source project and is not affiliated with or endorsed by Valve Corporation. Steam, Steam Deck, and SteamOS are trademarks of Valve Corporation.
