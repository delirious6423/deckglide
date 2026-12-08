# Changelog

All notable changes to **DeckGlide** are documented in this file.

## [v0.5.0] - 2026-12-08

### Added
- **Self-contained Wayland protocol build:** Vendored `protocols/wlr-layer-shell-unstable-v1.xml` (with attribution in `NOTICE`) so `make all` builds without requiring system `/usr/share/wlr-protocols`.
- **Zero-`RssAnon` `mmap` binary dictionary (`words.bin`):** Compiled 128-byte-aligned `DGWD` v1 arena via `deckglide-osk --compile-dict` during `make all` and `scripts/install.sh`, mapped read-only via `mmap` (`PROT_READ | MAP_PRIVATE`) with 26-bit character-mask pruning for `auto_correct`.
- **Direct `posix_spawn` OSK launcher:** Replaced `/bin/sh -c 'if pkill -x ...'` with `OskLauncher` using `posix_spawn` and tracked `pid_t`, eliminating shell forks and `/proc` scans on OSK summon/toggle.
- **Terminal modifiers & dual-role `L1` hold-chord:** Added full modifier flags (`Ctrl`, `Alt`, `Super`, `Shift`) to `OskCommand`, 4-state `ModLatch` (Off / One-Shot / Hold / Lock), CapsLock LED sync, `Ctrl`/`Alt`/`PgUp`/`PgDn` layout keys, and clickable idle terminal macro pills in the SmartBar.
- **Dual-trackpad hover filter, Voronoi hysteresis & trigger glide:** Added `PadHoverFilter`, symmetric `osk_pad_overlap = 0.62`, full-surface SmartBar trackpad reach, `+3.5 px` Voronoi gap snapping, and friction-free `L2`/`R2` trigger hold-and-glide swiping.
- **Compact `268 px` viewport, 3-state Ghost alpha & cursor auto-dock:** Reclaimed `92 px` of vertical space on `1280×800` displays, added `Solid` → `Translucent` → `Ghost` wireframe opacity modes (`osk_opacity_mode`), virtual-cursor auto-docking (`osk_auto_dock`), and zero-`RssAnon` per-buffer dirty-rect damage clipping.
- **Back-grip IPC (`L3`..`R5`) & 3-stage accelerated Backspace:** Added `L3`..`R5` and `QuickAccess` IPC bits (preserving external `L4` dictation with `l4 = none` default), `L5` Ctrl / `R5` accept / `R4` word-delete / `L3` Ghost shortcuts, 3-stage `BackspaceRepeater`, and HID IMU idle power-off / queue hygiene.
- **Gamescope `STEAM_OVERLAY` XCB backend & `steam_mode = osk_only`:** Added zero-build-dependency lazy `dlopen("libxcb.so.1")` non-focus-stealing overlay presenter for Gaming Mode alongside `steam_mode = yield | osk_only | ignore` coexistence.

### Performance & Verification
- `GlideEngine` dictionary `RssAnon`: `1,032 kB` → `12 kB` (**86× reduction** via `mmap` `words.bin`).
- `GlideEngine::load_dictionary()` cold load: `1.649 ms` → `0.117 ms` (**14.1× faster**).
- `GlideEngine::auto_correct()` latency: `0.370 ms` → `0.045 ms` (**8.2× faster**).
- Double-buffered `wl_shm` (`1280×H`): `3,686 kB` (`360 px`) → `2,744 kB` (`268 px`) (**`-942 kB` SHM**, **`+92 px`** viewport).
- Daemon `RssAnon` (`make memcheck`): `200 kB` (`<= 1,024 kB` gate).
- Automated test suite (`make test`): **154 passed, 0 failed** (`+53` new assertions, 0 compiler warnings).

---

## [v0.4.0] - 2026-12-08

### Added
- Unified **SmartBar** with `WORD` (prefix/glide completions) and `ACTION` pills (`keep <word>`, `word` delete via `Ctrl+Backspace`, `undo` last commit).
- Phone-style auto-capitalization (`osk_auto_capitalize`) with one-key Shift override.
- Double-tap Space to `. ` (`double_space_period`, `double_space_ms`) and auto-correct on Space (`auto_correct`).
- `PadTracker` unit test suite (`make test`) and daemon memory check target (`make memcheck`).

### Fixed
- Fixed right-pad idle haptic vibration and held `X` / D-pad firing on OSK open.
- Fixed OSK/IPC/double-space edge cases and strengthened default haptics.

---

## [v0.3.1] - 2026-12-07

### Added
- iPad-style **Split OSK mode** (`Split` key / `osk_split`) with transparent click-through center gap and independent 2-thumb rollover.
- **Trackpad Press-and-Glide** (short click = key tap, press-and-drag = glide word).
- 3-stage click-freeze pointer stabilization and CPU usage optimizations.

---

## [v0.3.0] - 2026-12-07

### Added
- Built-in native Wayland On-Screen Keyboard (`deckglide-osk`) with `wlr-layer-shell` window push, dual-trackpad typing, and Glide Typing with 10,000-word dictionary.

---

## [v0.2.1] - 2026-12-07

### Added
- Initial Apache-2.0 release of DeckGlide: lightweight Steam Deck Desktop Mode controller daemon with dual trackpads, circular/linear hi-res scrolling, real LRA haptics, soft-pull triggers, Steam-button chords, Gamepad mode toggle, and live `inotify` config hot-reload.
