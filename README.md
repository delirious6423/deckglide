# DeckGlide

Ultra-lightweight **Desktop Mode controller & on-screen keyboard for the Steam Deck** — dual-trackpad mouse, smooth hi-res scrolling, LRA haptics, soft-pull triggers, and a native glide-typing OSK **without keeping Steam running** (saves ~1.2–1.5 GB RAM from `steamwebhelper`).

Lives in `~/.local` and `~/.config`, survives SteamOS updates, Apache-2.0 licensed.

## Highlights

- **Tiny daemon:** ~`1.5 MB` PSS / `3.3 MB` RSS, `~0.29%` idle single-core CPU (`~50` wakeups/s). Uses lazy `sd-bus` (`libsystemd.so.0`, fallback `busctl`/`qdbus6`), cached `pread()` backlight reads, `pidfd_open()` Steam watch, and 20 ms adaptive idle pacing (instant 250 Hz wake on input).
- **On-demand OSK (`deckglide-osk`, `0 MB` closed):** Spawns via `posix_spawn` on `X` / `Steam + X`. Maps a precompiled `10,416`-word dictionary (`words.bin`, `mmap`, `0 B` heap) including English, Linux/SteamOS, dev, gaming, and agent-harness/vibe-coding terms.
- **Asymmetric Side-Rail ANSI Layout (Full Mode):**
  - **Left Macro Rail (`104 px`):** `Esc`, 3 customizable macro slots (`Copy`, `Sel All`, `Paste` by default), `Ctrl [L5]`.
  - **Center ANSI Grid (`972 px`):** Uniform `1u = 66.7 × 52.8 px` (`1.26:1` at `360 px`), pure bold text (`Bksp`, `Tab`, `Shift`, `Enter`, `123`, `Alt`, `Space`), plus `Super` (custom 2×2 Cairo icon) and `Close [B]` on Row 4 clear of `Bksp`.
  - **Right Nav Rail (`154 px`):** `PgUp | PgDn`, `Home | End`, `Del`, and `47.3 px` inverted-T arrow vectors.
- **One-Hand v5 (`640×360`):** 10-column iPhone-style grid (`1u = 48.9 × 56.0 px`, +19% key area) with the `76 px` Macro Rail mirrored to the inner edge (left when right-docked, right when left-docked) and a clean 6-key bottom row.
- **Inline `Layout` Strip & Long-Press Macro Picker:** Top-left `Layout` button above `Esc` toggles an in-bar strip (`Full`, `Split`, `1H Left`, `1H Right`, `Top`/`Bottom`, `Ghost`, `Close` in One-Hand, `Done`). Hold any macro slot (`420 ms`) to swap between `Copy`, `Paste`, `Sel All`, `Undo`, `Refresh`, `Find`, `^C Stop`, and `^R Hist` (saved to `osk_macros`).
- **Viewport & Visuals:** `268 px` stock default (`~132 px` shorter than Steam's `~400 px` OSK) or `360 px` ANSI-proportioned; pushes windows up via `wlr-layer-shell` (`osk_exclusive_zone`), cycles **Solid → Translucent → Ghost wireframe** (`L3` / `Layout → Ghost`), auto-docks away from the cursor, and uses a calm dark-slate palette (cerulean word pills, teal `keep`/`undo`, indigo macros, dusty-rose `Close`/`del word`).
- **Smart Typing & Glide:** Dual-trackpad hover + press/trigger (`L2`/`R2`) glide typing with live candidate preview and dirty-rect neon trail, touchscreen tap/glide, gamepad D-Pad/stick nav (`A` selects), auto-cap, double-space `. `, alpha-bucketed autocorrect (32 contractions + `"i"`→`"I"`, shell/path/URL suppression, suffix matching), auto-learn on `keep <word>` (`~/.config/deckglide/user_words.txt`), 91-entry bigram next-word predictor, and **permanent word/undo pills while idle** (cleared only on real context changes like `Esc`, `Enter`, cursor arrows, pointer leave, suspend, reconnect, or close). `del word` stays pinned right (`Ctrl+Backspace`, touchscreen hold-repeat).
- **Trackpads & Triggers:** Right pad pointer with inertia, jitter filter, 3-stage click-freeze, soft press (`rpad_click_force`), and LRA haptics; left pad hi-res scroll (`circular` or `linear` for horizontal scroll); `L2`/`R2` soft-pull right/left click.
- **Modes & Safety:** Gamescope overlay (`steam_mode = osk_only`, lazy `libxcb.so.1`), auto-pause for Steam, `CLOCK_BOOTTIME` suspend recovery, live `inotify` + `SIGHUP` hot-reload. Hold `Menu` `1.2 s` to toggle Desktop ↔ partial Xbox Gamepad mode (analog triggers only, no Guide button, tap-only Start, no back paddles).
- **Virtual Desktops (`desktop_double_tap`):** Clean double-tap `L1` = prev, `R1` = next (creates up to 10, then wraps); trackpad motion/scroll is allowed during taps. Hold `L1+R1` `0.8 s` to delete an empty desktop. Needs the bundled KWin script (`./install.sh --no-vd-script` opts out). Requires `l1 = KEY_LEFTCTRL`, `r1 = KEY_LEFTALT`.
- **Brightness Memory (`brightness_remember`):** Saves to `~/.local/state/deckglide/brightness` and restores via KDE `ScreenBrightness` (`sd-bus`, fallback `busctl` / sysfs / `steamos-priv-write`). On Steam/Game Mode entry, the `12 s` settle gate waits for `steamwebhelper`, ignores Steam's auto-apply, then writes your Desktop brightness. *(Cosmetic note: Game Mode writes sysfs directly, so Steam's slider may look stale until you drag it.)*

## Install

Prebuilt release (no `sudo` or `steamos-readonly disable`):
```bash
tar -xzf deckglide-v0.6.5-linux-x86_64.tar.gz && cd deckglide-v0.6.5-linux-x86_64
./install.sh            # daemon + OSK (or: ./install.sh --no-osk)
./uninstall.sh          # keeps ~/.config/deckglide/
```

From source (needs `g++` C++20, `make`, `wayland-scanner`, `cairo`, `wayland-protocols`, `systemd-libs` headers; `protocols/wlr-layer-shell-unstable-v1.xml` is vendored):
```bash
make && make test && make memcheck && ./scripts/install.sh
```
On-device Wayland OSK harnesses: `python3 tests/osk_verify.py`, `python3 tests/osk_fast_type.py`.

## Controls & Chords

| Input | Default | Input | Default |
|---|---|---|---|
| D-Pad / `A` / `B` | Arrows / `Enter` / `Esc` | `L1` / `R1` | `LeftCtrl` / `LeftAlt` |
| `X` / `Y` | Toggle OSK / `Space` | `L2` / `R2` | Right / Left click |
| `Menu` / `View` / `…` | `Esc` / `Tab` / Right click | `L3` / `R3` | none / Left click |
| `L4` / `L5` | `LeftShift` / `Super` | `R4` / `R5` | `PageUp` / `PageDown` |
| Pad press (L / R) | Middle / Left click | | |

- **Steam chords:** tap = `Super`, `+X` = OSK, `+B` hold `0.8 s` = `Alt+F4`, `+R1` = screenshot (`KEY_SYSRQ`), `+D-Pad/Stick Up/Down` = brightness, `+Right pad` = zoom (Desktop) / cursor (Gamepad).
- **While OSK is open:** `X` Bksp (hold-repeat), `Y` Space, `L1` Shift/Caps, `R1` Symbols, `Menu` Enter, `L2`/`R2` glide (or Bksp/Enter unhovered), `View` Move Top/Bot, `B` Close, `L3` Ghost alpha, `L5` Ctrl, `R4` delete word, `R5` accept top suggestion, `L4` Shift (`l4 = cmd:…` for dictation).

## Configuration

Edit `~/.config/deckglide/config.ini` (auto hot-reloads). Personal words go in `~/.config/deckglide/user_words.txt` (one per line; auto-updated by `keep <word>`).

- **`[Trackpads]`:** `rpad_sensitivity`, `rpad_accel`, `rpad_jitter`, `rpad_decay`, `rpad_click_force`, `lpad_click_force`, `lpad_scroll_mode` (`circular|linear`), `lpad_scroll_sens`, `lpad_circular_sens`, `lpad_decay`, `natural_scroll`
- **`[Sticks]` / `[Haptics]`:** `rstick_speed`, `stick_deadzone`, `trigger_click_threshold`, `haptics_enabled`, `haptics_click_us`, `haptics_move_us`, `haptics_scroll_us`, `haptics_move_step`
- **`[General]`:** `auto_pause_steam`, `steam_mode` (`yield|osk_only|ignore`), `mode_hold_ms`, `osk_backend` (`builtin|plasma|custom|none`), `osk_height` (`268`), `osk_opacity_mode` (`0|1|2`), `osk_auto_dock`, `osk_exclusive_zone`, `osk_split`, `osk_one_hand` (`off|left|right`), `osk_one_hand_width`, `osk_one_hand_height`, `osk_pad_dpi`, `osk_pad_overlap`, `osk_auto_capitalize`, `double_space_period`, `double_space_ms`, `auto_correct`, `osk_macros` (`copy,sel_all,paste`), `config_version`, `brightness_remember`, `desktop_double_tap`, `desktop_double_tap_ms`, `osk_command`, `osk_close_command`
- **`[Bindings]`:** Map any button to `KEY_*`, `BTN_*`, `osk`, `none`, or `cmd:<shell>`. Existing configs are never auto-migrated; to adopt v0.6+ back-button defaults, paste `l3 = none`, `r3 = BTN_LEFT`, `l4 = KEY_LEFTSHIFT`, `r4 = KEY_PAGEUP`, `l5 = KEY_LEFTMETA`, `r5 = KEY_PAGEDOWN`.

## Troubleshooting

- **Diagnostics:** `deckglide --doctor` (checks hidraw/uinput, KWin script + shortcuts, OSK binary, config version, backlight).
- **Logs:** `journalctl --user -u deckglide.service -f`
- **No input?** DeckGlide pauses when Steam is running (`steam_mode`). Check `ls -l /dev/hidraw*` if permissions fail.
- **Brightness:** Compare `cat ~/.local/state/deckglide/brightness` with the panel; Game Mode jumps at ~12 s after `steamwebhelper` starts are expected.
- **Desktop switching:** Confirm `qdbus6 org.kde.kglobalaccel /component/kwin org.kde.kglobalaccel.Component.shortcutNames | grep DeckGlide` shows 3 entries; re-run `./install.sh` if missing.
- **Dev env vars:** `DECKGLIDE_OSK_BIN`, `DECKGLIDE_FORCE_X11=1`, `DECKGLIDE_X11_DISPLAY`, `DECKGLIDE_OSK_DEBUG=1`, `DECKGLIDE_DEBUG_PAD=1`, `DECKGLIDE_DEBUG_BRIGHTNESS=1`.

## License & Attribution

- [CHANGELOG.md](CHANGELOG.md) · [LICENSE](LICENSE) (Apache-2.0) · [NOTICE](NOTICE)
- Word list derived from [first20hours/google-10000-english](https://github.com/first20hours/google-10000-english) (MIT) with Linux/SteamOS/dev/agent-harness additions; `protocols/wlr-layer-shell-unstable-v1.xml` © Drew DeVault. Not affiliated with Valve Corporation.
