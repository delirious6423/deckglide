# DeckGlide

A clean-room, ultra-lightweight (**daemon-only ~0.5–0.8 MB PSS / ~2–3 MB RSS; the on-demand OSK adds memory only while open**) **Desktop Mode controller & on-screen keyboard replacement for the Steam Deck**—giving you dual-trackpad mouse control, pixel-smooth hi-res circular scrolling, real LRA haptics, soft-pull triggers, and a native Steam Deck-style dual-trackpad + Glide Typing keyboard **without keeping Steam running in memory**.

> **Scope:** Built for **Desktop Mode** productivity and optional **Gamescope Gaming Mode** OSK coexistence (`steam_mode = yield | osk_only | ignore`).

---

## Why DeckGlide?
In SteamOS Desktop Mode, keeping Steam running solely for trackpad/controller input typically consumes **1.2–1.5 GB of RAM** due to `steamwebhelper` (Chromium). Exiting Steam drops you into basic firmware Lizard Mode with no scrolling, no haptics, and no custom bindings.

**DeckGlide** replaces Steam Input (and optionally the on-screen keyboard) in Desktop Mode with a zero-dependency daemon (libc/libm only; the OSK additionally needs `wayland-client` + `cairo`, and runtime helpers shell out to `qdbus6`/`pkill`/`grep`/`busctl`/`pkexec`/`kreadconfig6`)—and lives entirely inside your home directory (`~/.local` and `~/.config`) so it **survives reboots and SteamOS updates**.

## Features
* **Apache-2.0 Licensed** — clean-room C++20 implementation.
* **Built-in Native Wayland & Gamescope OSK (`deckglide-osk`, default-on & optional):**
  * **0 MB RAM when closed** — spawns via direct `posix_spawn` when toggled with `X` or `Steam + X` (no `/bin/sh` or `pkill` scan), and maps its precompiled ~10,000-word (9,963 compiled) dictionary (`words.bin`) read-only via `mmap` (**`12 kB` `RssAnon`**, `14×` faster cold load).
  * **Compact `268 px` Viewport, 3-State Ghost Alpha & Auto-Dock:** Pushes windows cleanly above the keyboard (Wayland `wlr-layer-shell` exclusive zone) without stealing focus, reclaims `92 px` on `1280×800` displays, cycles **Solid → Translucent → Ghost wireframe** (`L3` / `osk_opacity_mode`), auto-docks away from the cursor (`osk_auto_dock`), and clips redraws with zero-`RssAnon` dirty-rect damage.
  * **Dual-Trackpad Typing, Adaptive Hover Filter & Trigger Glide:** Glowing thumb cursors with `PadHoverFilter` jitter suppression, `+3.5 px` Voronoi key hysteresis, full-surface SmartBar trackpad reach, symmetric `osk_pad_overlap = 0.62`, **Trackpad Press-and-Glide**, and friction-free **`L2`/`R2` hold-and-glide** swiping.
  * **iPad-style Split Mode (`Split` key / `osk_split`):** Splits the keyboard into left/right floating panels with a transparent click-through center gap and independent 2-thumb rollover.
  * **Terminal Modifiers, Dual-Role `L1` & Idle Macro SmartBar:** Full `Ctrl`/`Alt`/`Super`/`Shift` modifier support with 4-state `ModLatch` (one-shot tap, hold-chord across multiple letters, double-tap lock), CapsLock LED sync, `Ctrl`/`Alt`/`PgUp`/`PgDn` keys, and clickable idle terminal macro pills in the SmartBar (with the red `word` delete pill pinned at the right end).
  * **One-Sided Mode (`1Hand` key / `osk_one_hand = left|right`):** Compact ~640×360 panel (~0.55 height/width like phone keyboards) anchored to one side (bottom by default; `Move` flips top/bottom) so a single thumb/trackpad reaches every key without spanning the whole screen — either pad maps the whole panel. (Wayland panel resize; on the Gamescope/X11 presenter the window resize is implemented but still needs live Gaming-Mode verification.) `1Hand` cycles Full → Right → Left → Full; panel size via `osk_one_hand_width`/`osk_one_hand_height`.
  * **Glide / Swipe Typing & Unified SmartBar:** ~10,000-word (9,963 compiled) `mmap` frequency dictionary, glowing cyan trail, personal wordlist (`~/.config/deckglide/user_words.txt`), and a unified **SmartBar** displaying blue word/prefix completion pills alongside amber contextual action pills (`keep <word>`, `undo` last commit) plus a persistent **red `word` pill pinned to the right edge beside `Bksp`** — always visible (fresh open, after idle, or after dictation) and deleting the focused app's last word via `Ctrl+Backspace`, including externally inserted (dictated/pasted) text; repeated taps delete earlier words, and holding it on the touchscreen (past a 320ms delay, like `Bksp` hold-repeat) keeps deleting words until you lift.
  * **Smart Typing Helpers:** Phone-style **auto-capitalization** (`osk_auto_capitalize`) with one-key Shift override, **double-tap Space to `. `** (`double_space_period`, `double_space_ms`), **auto-correct on Space** (`auto_correct`) with 26-bit char-mask pruning and instant `keep <word>` undo, and a **3-stage accelerated Backspace** repeat curve.
  * **Touchscreen input:** tap and glide-type directly on the touchscreen, plus full gamepad navigation — D-Pad / left stick moves key focus, `A` selects the focused key.
  * **Steam Deck-style on-key controller badges & back-grip shortcuts:** `X` Backspace (3-stage hold-to-repeat), `Y` Space, `L1` dual-role Shift/Caps, `R1` Symbols, `Menu` Enter, `L2`/`R2` click/hold-to-glide (or Backspace / Enter when unhovered), `View` (`Options`) Move Top/Bottom, `B` Close, plus back grips (`L3` Ghost alpha, `L5` Ctrl, `R4` word-delete, `R5` accept suggestion; `L4` = Shift by default; set `l4 = cmd:…` for dictation while the OSK is open).
  * **Gamescope Gaming Mode Overlay (`steam_mode = osk_only`):** Zero-build-dependency lazy `dlopen("libxcb.so.1")` `STEAM_OVERLAY` presenter for non-focus-stealing OSK coexistence in Gaming Mode.
  * **Optional:** Switch to KDE Plasma Keyboard, any custom keyboard, or none via `osk_backend = builtin | plasma | custom | none` in `config.ini` (or install with `./install.sh --no-osk`).
* **Dual Trackpads + Real LRA Haptics:**
  * Right trackpad pointer with micro-jitter filter, smooth acceleration, trackball inertia, 3-stage click-freeze stabilization, soft-press clicks (`rpad_click_force = 0.06`), and real `HIDIOCSFEATURE` LRA haptics.
  * Left trackpad pixel-smooth hi-res scrolling (`REL_WHEEL_HI_RES`) with **Circular** and **Linear** modes. Circular mode has no horizontal scroll — use Linear mode for horizontal scrolling.
* **Soft-Pull Triggers (`L2`/`R2`)** for effortless right/left clicking.
* **Steam-Button Chords** (active in both Desktop and Gamepad modes):
  * `Steam` (tap, Desktop Mode): Application Launcher (`Super`)
  * `Steam + X` (or `X`): Toggle On-Screen Keyboard
  * `Steam + B` (hold 0.8s): `Alt + F4`
  * `Steam + R1`: Screenshot (`KEY_SYSRQ` / PrintScreen — depends on Spectacle's PrintScreen binding being configured)
  * `Steam + D-Pad / Left Stick Up/Down`: Screen Brightness
  * `Steam + Right Trackpad`: Zoom (`Ctrl + Scroll`) in Desktop Mode, or temporary mouse cursor in Gamepad Mode
* **Desktop ↔ Gamepad Mode Toggle:** Hold `Menu` for 1.2s (double haptic pulse) to switch to a **partial** virtual Xbox-style gamepad for non-Steam games/emulators. Limitations: triggers are analog axes only (no digital click buttons), there is no Guide button (`BTN_MODE` always up), `Start` is tap-only (Menu tap), and the back paddles (L4/L5/R4/R5) are dropped.
* **Virtual Desktops via Double-Tap (`desktop_double_tap`, on by default):** In Desktop Mode, clean double-tap `L1` = previous desktop, clean double-tap `R1` = next desktop. "Next" on the last desktop auto-creates a new one (up to 10, then wraps); previous wraps to last. Only clean taps count — any other button, trackpad click, or stick input during the hold marks the tap dirty, so Ctrl+click, Ctrl+C and Alt+Tab never switch desktops (moving or scrolling with the trackpads is allowed so you can switch while aiming the cursor). Holding `L1`+`R1` together for 0.8s deletes the current desktop if it is empty (refused when occupied — minimized and sticky/on-all-desktops windows also count as occupying — or when it is the only desktop). The double-tap window constrains tap *duration* too: each tap must be shorter than the window, and the two releases must fall within the window. Requires the bundled KWin script (installed by default; `./install.sh --no-vd-script` opts out and double-tap then falls back to plain prev/next). Set `desktop_double_tap = false` to disable; `desktop_double_tap_ms` (150–600, default 300) tunes the window. Requires `l1 = KEY_LEFTCTRL` and `r1 = KEY_LEFTALT`; rebinding either disables the gestures. Hold-to-delete has no fallback without the KWin script.
* **Brightness Memory (`brightness_remember`, on by default):** Remembers your last-used screen brightness across reboots, suspend/resume, and Steam/Gaming Mode transitions (including deliberate changes made in Gaming Mode after the settle window below), restoring it shortly after startup via KDE ScreenBrightness when available (falling back to sysfs / `steamos-priv-write`) so the taskbar widget stays in sync. Saved to `~/.local/state/deckglide/brightness`. A brightness change made during the startup grace period or while Steam is running is treated as user-won: it is saved and the pending restore is skipped, so it is never clobbered — with one exception: for the first 12 seconds after Steam/Gaming Mode starts, panel changes are ignored and the then-current value becomes the adoption baseline, because Steam auto-applies its own stored brightness on entry and that automatic apply must not overwrite your Desktop value; at settle end your memorised value is written to the panel instead, so Game Mode carries the Desktop brightness (deliberate changes after the window still win and carry back). **Known cosmetic limitation:** that settle-end apply in Game Mode writes sysfs directly (there is no KDE there), so Steam's Quick Access brightness slider can display a stale percentage until you next move it — the actual panel brightness is the applied value, and your next slider drag both re-syncs the display and becomes the new memorised value carried back to Desktop. Set `brightness_remember = false` to disable.
* **Auto-Pause for Steam & Suspend/Resume Safe:** Automatically yields when Steam/Gaming Mode runs, and uses `CLOCK_BOOTTIME` to recover cleanly from sleep.
* **Live Hot-Reload (`inotify` + `SIGHUP`):** Edit `~/.config/deckglide/config.ini` and save—changes apply immediately.

---

## Quick Install (Prebuilt Binary — Recommended)

No `steamos-readonly disable`, `sudo`, or compiler required—SteamOS already grants the `deck` user access to `/dev/hidraw*` and `/dev/uinput`.

Download the latest release from [GitHub Releases](https://github.com/delirious6423/deckglide/releases/latest) and run:
```bash
tar -xzf deckglide-v0.6.5-linux-x86_64.tar.gz
cd deckglide-v0.6.5-linux-x86_64
./install.sh          # Full install (daemon + built-in OSK)
# or: ./install.sh --no-osk   (daemon only)
```

To uninstall at any time (binaries, service and KWin script are removed; your config in `~/.config/deckglide/` — including `user_words.txt` — is kept, remove it manually if desired):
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
make test     # runs 352 unit & regression assertions (header-level, in tests/)
make memcheck # verifies daemon RssAnon <= 1,024 kB and VmRSS <= 4,096 kB
./scripts/install.sh
```

On-device OSK harnesses (fake-daemon SEQPACKET drivers against the real
`deckglide-osk`; need a running Wayland session):
```bash
python3 tests/osk_verify.py     # gate trials, burst taps, paced pad, one-hand paths
python3 tests/osk_fast_type.py  # full paragraph at burst speed + 30ms/char, text-diffed
```

---

## Configuration
On first run, DeckGlide creates `~/.config/deckglide/config.ini`. Any edits you save hot-reload automatically:
* **`[Trackpads]`:** `rpad_sensitivity`, `rpad_accel`, `rpad_jitter`, `rpad_decay`, `rpad_click_force`, `lpad_click_force`, `lpad_scroll_mode` (`circular` or `linear`), `lpad_scroll_sens`, `lpad_circular_sens`, `lpad_decay`, `natural_scroll`
* **`[Sticks]`:** `rstick_speed`, `stick_deadzone`, `trigger_click_threshold`
* **`[Haptics]`:** `haptics_enabled`, `haptics_click_us`, `haptics_move_us`, `haptics_scroll_us`, `haptics_move_step`
* **`[General]`:** `auto_pause_steam`, `steam_mode` (`yield`, `osk_only`, `ignore`), `mode_hold_ms`, `osk_backend` (`builtin`, `plasma`, `custom`, `none`), `osk_height` (default `268`), `osk_opacity_mode` (`0` solid, `1` translucent, `2` wireframe ghost), `osk_auto_dock`, `osk_exclusive_zone`, `osk_split`, `osk_one_hand` (`off|left|right`), `osk_one_hand_width`, `osk_one_hand_height`, `osk_pad_dpi`, `osk_pad_overlap`, `osk_auto_capitalize`, `double_space_period`, `double_space_ms`, `auto_correct`, `config_version`, `brightness_remember`, `desktop_double_tap`, `desktop_double_tap_ms`, `osk_command`, `osk_close_command`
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
  (Note: upstream v0.5.0 defaulted `l4 = none` for external dictation; existing configs keep whatever they already have.)

### Default bindings (from `config.ini` defaults)

| Input | Default | Input | Default |
|---|---|---|---|
| D-Pad Up/Down/Left/Right | Arrow keys | L1 / R1 | LeftCtrl / LeftAlt |
| A / B | Enter / Esc | L2 / R2 (soft-pull) | Right / Left click |
| X | Toggle OSK | L3 | none |
| Y | Space | R3 | Left click |
| Menu (tap) | Esc | L4 | LeftShift |
| Options (View) | Tab | R4 | PageUp |
| Quick Access (…) | Right click | L5 | Super (LeftMeta) |
| Left pad press | Middle click | R5 | PageDown |
| Right pad press | Left click |  |  |

Hold `Menu` 1.2s toggles Desktop/Gamepad mode. Steam chords: tap = Super, `+X` = OSK, `+B` hold = Alt+F4, `+R1` = screenshot, `+D-Pad/Stick Up/Down` = brightness.

---

## Troubleshooting

* **Logs:** `journalctl --user -u deckglide.service -f`
* **Diagnostics:** run `deckglide --doctor` — checks hidraw/uinput access, KWin script + shortcut registration, OSK binary vs `osk_backend`, config version, and backlight state, with a fix hint per failure (exit code non-zero on failure; KWin checks run only when `desktop_double_tap` is on, backlight checks only when `brightness_remember` is on).
* **Controller does nothing?** If Steam is running (Gaming Mode or Steam client open on desktop), DeckGlide intentionally pauses/yields (see `steam_mode`) — quit Steam or use Gaming Mode's own input. Check with `deckglide --doctor`.
* **Brightness jumps or a slider disagrees after switching modes?** Mostly expected behaviour — here's the sequence. On entering Game Mode, Steam first auto-applies its own stored brightness; ~12 seconds later (the settle window, see **Brightness Memory** above) DeckGlide overwrites it with your memorised value, so a visible panel jump at settle end is normal. Steam's Quick Access slider may keep showing its old percentage after that overwrite because DeckGlide writes sysfs directly in Game Mode (no KDE to sync through) — the *panel* brightness is authoritative, and the next slider drag re-syncs the display and is memorised. Brightness changes made in the first 12 seconds after Steam starts are ignored by design (they can't be distinguished from Steam's entry apply). On Desktop, the taskbar widget stays in sync because restores go through KDE's `ScreenBrightness`; writing `/sys/class/backlight/*/brightness` directly bypasses that cache and will make the widget stale. To diagnose: `deckglide --doctor`, compare `cat ~/.local/state/deckglide/brightness` with the panel, and run the daemon once with `DECKGLIDE_DEBUG_BRIGHTNESS=1` (see below) to see adopt/skip/settle decisions in the journal.
* **Dev env vars:** `DECKGLIDE_OSK_BIN` (custom OSK binary path), `DECKGLIDE_FORCE_X11=1` (force the Gamescope/X11 presenter), `DECKGLIDE_X11_DISPLAY` (X11 display for the Gamescope presenter, e.g. to pick `:1` vs `:0`), `DECKGLIDE_OSK_DEBUG=1` (OSK pad-tap diagnostics), `DECKGLIDE_DEBUG_PAD=1` (daemon pad diagnostics), `DECKGLIDE_DEBUG_BRIGHTNESS=1` (brightness adopt/skip/settle-seed/entry-apply diagnostics).
* **hidraw permissions:** `ls -l /dev/hidraw*` — SteamOS normally grants the `deck` user read/write; `--doctor` verifies this.
* **Virtual desktops not switching?** Verify the KWin script: `deckglide --doctor`, or `qdbus6 org.kde.kglobalaccel /component/kwin org.kde.kglobalaccel.Component.shortcutNames | grep DeckGlide` should list all three DeckGlide shortcuts. Re-run `./install.sh` to reinstall/re-enable the script.

---

## License & Attribution
* See [CHANGELOG.md](CHANGELOG.md) for full release history.
* Licensed under the **Apache License, Version 2.0**—see [LICENSE](LICENSE).
* Includes the ~10,000-word (9,963 compiled) English frequency list (`data/words.txt`) derived from [first20hours/google-10000-english](https://github.com/first20hours/google-10000-english) (MIT License) and the vendored `protocols/wlr-layer-shell-unstable-v1.xml` protocol definition (Copyright © 2017 Drew DeVault)—see [NOTICE](NOTICE).
* This project is an independent open-source project and is not affiliated with or endorsed by Valve Corporation. Steam, Steam Deck, and SteamOS are trademarks of Valve Corporation.
