# Changelog

All notable changes to DeckGlide are documented here.
Format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/);
this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.5.0] - Unreleased

### Added
- **Virtual desktops via double-tap** (`desktop_double_tap`, on by default): clean
  double-tap `L1`/`R1` switches to previous/next desktop (next at the last desktop
  auto-creates one via the bundled KWin script, cap 10 then wraps); holding
  `L1`+`R1` for 0.8s deletes the current desktop if empty. Only clean taps count —
  any other input during the tap (including trackpad motion/scroll) marks it dirty.
  Install with `--no-vd-script` to opt out; the tap window also constrains tap
  duration (`desktop_double_tap_ms`, 150–600).
- **Brightness memory** (`brightness_remember`, on by default): remembers the
  last-used backlight level across reboots, suspend/resume, and Steam/Gaming Mode
  transitions, restoring it shortly after startup. A brightness change made during
  the startup grace period or while Steam is running is treated as user-won:
  saved and never clobbered by the pending restore.
- **`deckglide --doctor`**: read-only diagnostics (hidraw/uinput presence and
  permissions incl. Deck controller identity, KWin script/shortcut registration,
  OSK binary vs `osk_backend`, config path + version, backlight state, Steam
  running state) with a fix hint per failure; exits non-zero on failure.
- **`make dist`**: builds the release tarball with exactly the layout
  `install.sh` expects, failing if any expected file is missing or not executable.
  `make install` now delegates to `scripts/install.sh` (single install path).

### Changed
- **Stock back-button defaults**: `l3=none`, `r3=BTN_LEFT`, `l4=KEY_LEFTSHIFT`,
  `r4=KEY_PAGEUP`, `l5=KEY_LEFTMETA`, `r5=KEY_PAGEDOWN`. Existing configs are
  never auto-edited: configs with `config_version < 2` load as-is with one warning
  listing any of the six keys still at pre-stock values plus a paste-in snippet.
  New configs write `config_version = 2`.
- **Single version source** (`kDeckGlideVersion` in `src/config.hpp`), bumped to
  0.5.0; Makefile derives the dist version from it.
- **README corrections**: memory figure scoped to the daemon (OSK is on-demand),
  "zero dependencies" scoped to the daemon (OSK needs wayland-client + cairo;
  runtime shells out to `qdbus6`/`pkill`/`grep`), Gamepad Mode documented as
  partial-Xbox (analog triggers only, no Guide, tap-only Start, paddles dropped),
  Steam+R1 screenshot documented as `KEY_SYSRQ`/Spectacle-dependent, touch input
  and D-pad OSK navigation documented, Circular scroll horizontal caveat,
  hold-delete empty-only refusal (minimized/sticky windows count as occupying),
  troubleshooting section and a default-bindings table.

### Fixed
- Stale Steam-chord/Menu timers surviving OSK dwell time could fire screenshot,
  brightness, Alt+F4, or media actions on OSK close; chord entry now seeds all
  prev-state from physical buttons, and the Alt+F4 timer only starts on a rising
  edge inside the chord.
- `reset_all_inputs()` zeroed edge-debounce timestamps and left stale OSK
  suppression flags across config reload, mode toggle, resume, HID errors, and
  Steam pause; resets now preserve debounce, sync prev-state from physical
  buttons, and recompute suppression. Menu mode-toggle uses the same sync path.
- Gamepad device open failure at mode-toggle left the daemon wedged in Gamepad
  Mode with no device; it now reverts to Desktop Mode with a log line, and uinput
  retries no longer block HID polling (Menu-hold escape stays reachable).
- Config parser hardening: key-aware `#` comment stripping (a trailing comment
  mentioning `cmd:`/`osk_command` no longer poisons a line), case-insensitive
  `osk`/`cmd:`/key names, and unknown binding/enum values now log a loud warning
  and retain the previous value on hot-reload instead of silently becoming `none`.
- Installer/uninstaller: release-sibling binaries preferred over stale `../build`,
  `--no-osk` removes stale OSK binary/wordlist on reinstall, KWin shortcut
  registration is verified after enabling (warning on failure), uninstall pkills
  the daemon as a backstop, deletes the kwinrc enabled key, and removes `*.new`
  staging files.

### Known limitations
- Reboot brightness persistence is daemon-restart-verified; first-boot-after-reboot
  restore follows the same code path (manual checklist in the PR).
- Deferred to a follow-up OSK reliability change (stacked PR): OSK IPC tap
  reliability at spawn and rapid-typing edge cases.
