# Changelog

All notable changes to **DeckGlide** are documented in this file.

## [Unreleased]

### Added
- **OSK v5 Asymmetric Side-Rail ANSI Layout (Full Mode).** `104 px` Left Macro
  Rail (`Esc`, 3 customizable macro slots, `Ctrl [L5]`), uniform `13.5u` ANSI
  center grid (`1u = 66.7 × 52.8 px`, `1.26:1` at `360 px`), and `154 px` Right
  Nav Rail (`PgUp | PgDn`, `Home | End`, `Del`, widened `47.3 px` inverted-T
  arrow vectors). `Super` (custom 2×2 rounded-square Cairo icon) and `Close [B]`
  sit on Row 4 bottom-right, 4 rows away from `Bksp`.
- **Inline `Layout` Strip & Long-Press Macro Picker.** Top-left `Layout` button
  pinned directly above `Esc` opens an in-surface SmartBar strip (`Full`,
  `Split`, `1H Left`, `1H Right`, `Top`/`Bottom`, `Ghost`, `Close` in One-Hand,
  `Done`). Holding any macro slot (`420 ms`) opens an inline picker (`Copy`,
  `Paste`, `Sel All`, `Undo`, `Refresh`, `Find`, `^C Stop`, `^R Hist`) and
  persists the choice to `osk_macros` in `config.ini` (default
  `copy,sel_all,paste`).
- **One-Hand v5 10-column iPhone-style layout.** `76 px` Macro Rail mirrored to
  the inner edge (left when right-docked, right when left-docked) so QWERTY
  always hugs the physical bezel (+19% letter-key area), freeing Row 4 down to
  6 roomy keys (`Alt`, `Space`, arrows). Added responsive key-label and
  controller-badge auto-fitting plus scaled vector arrow triangles.
- **Persistent lazy `sd-bus` D-Bus client (`src/dbus_client.hpp`).** Loads
  `libsystemd.so.0` lazily for zero-subprocess `ScreenBrightness` restores and
  KWin virtual desktop shortcuts, with automatic reconnect and `qdbus6`/`busctl`
  fallback.
- **Dictionary, autocorrect & SmartBar upgrades:**
  - Expanded `data/words.txt` from 10,000 to **10,310 words** (+310 Linux,
    SteamOS, dev, gaming, and everyday terms; `words.bin` `187 KB`).
  - Alpha-bucketed `auto_correct()` (~15–20× faster), 33 unambiguous
    contractions + standalone `"i"` → `"I"`, shell/path/URL/identifier
    suppression, extended suffixes (`-ness`, `-ment`, `-able`, `-ible`, `-ful`,
    `-less`, `-tion`, `-ation`), and auto-learn on `keep <word>` tap into
    `~/.config/deckglide/user_words.txt`.
  - 91-entry static sorted bigram next-word predictor shown after Space.
  - Live glide candidate preview while dragging (~70 ms throttle).

### Changed
- **Cohesive OSK dark-slate palette.** Charcoal typing keys, deep slate
  mods/nav, cerulean sky-blue word suggestion pills, muted teal `keep`/`undo`,
  soft indigo Macro Rail (with subtle `···` swap dots), and muted dusty-rose
  `Close` / `del word` (renamed from `"word"`).
- **Permanent word suggestion & undo pills while idle.** Idle timeout no longer
  wipes suggestions/undo/history mid-thought; real context changes (cursor
  arrows, `Esc`/`Enter`, pointer leave, suspend, reconnect, closing OSK) still
  clear state.
- **Daemon Tier 1 + Tier 2 optimizations:** Cached `pread()` backlight reads,
  raw `/proc` scan + `pidfd_open()` Steam/webhelper exit wakeup, adaptive 20 ms
  idle pacing (gated on effective input), `-flto=auto` + `--gc-sections` +
  `strip --strip-unneeded` (binaries ~50% smaller: `976 KB` daemon, `1.1 MB`
  OSK), OSK vector `.reserve()` calls, and dirty-rect glide trail damage.
- **Dynamic gamepad navigation.** `step_focus()` now derives row/column counts
  from the active layout (Full v5 / One-Hand v5 / Split).

### Fixed
- **Game Mode brightness settle gate (`steamwebhelper` readiness).** The 12s
  settle countdown now waits until `steamwebhelper` is running (including
  slow Steam updater launches and post-update re-execs) instead of starting on
  the updater process and expiring too early.
- **L1/R1 virtual desktop switching during trackpad use.** Trackpad motion and
  scroll inertia no longer mark L1/R1 double-taps (or L1+R1 hold-delete) dirty.
- **Glide-typing trace disappearance.** Fixed zero-size `DamageBox::include_rect`
  skipping previous glide trail points.
- **Ghost Wireframe vector icon contrast.** Added `2.6 px` dark under-strokes to
  Cairo arrow triangles and the new 2×2 `Super` icon.

---

## [v0.6.5] - 2026-12-15

### Changed
- **Persistent red word-delete pill.** The SmartBar `word` pill (Ctrl+Backspace)
  is now always visible — on fresh open, after the 2s idle history clear, and
  after externally inserted text such as dictation or paste, which never
  entered OSK typed-history — and is rendered in reserved red (amber remains
  for transient actions, blue for suggestions). It is pinned to the right edge
  of the bar (right panel in Split Mode), beside `Bksp`, for thumb reach;
  repeated taps delete successive words. The idle macro bar carries the same
  red pill at its right end. Holding the pill on the touchscreen (past the
  same 320ms delay as `Bksp` hold-repeat) now keeps deleting words every
  180ms until release, with no extra delete on release; trackpad taps on
  the pill stay single-shot.

### Fixed
- **Brightness memory across Game Mode switches**: Steam reapplies its own
  stored brightness shortly after a Gamescope session starts; the paused
  daemon's poll adopted that automatic apply as a user change, overwriting
  the memorised Desktop value (visible as always returning to ~39% /
  raw 231940 after Game Mode). A 12s settle gate (`BrightnessSettleGate`)
  now arms on Steam pause/coexist entry — before the pause-entry capture —
  ignores panel changes during the window, and seeds the then-current
  value as the adoption baseline without saving it. At settle end the
  memorised value is then written to the panel (so Game Mode carries the
  Desktop brightness) and becomes the new baseline. Deliberate Quick Access
  changes after the settle window still win and carry back to Desktop
  (last-change-wins); changes made inside the window are ignored. Set
  `DECKGLIDE_DEBUG_BRIGHTNESS=1` for adopt/skip/settle-seed diagnostics.
  Known cosmetic limitation: the settle-end apply writes sysfs directly
  (no KDE in Game Mode), so Steam's Quick Access slider may display a
  stale percentage until it is next moved — the actual panel brightness
  is the applied value, and dragging the slider re-syncs it (see README
  Troubleshooting, "Brightness jumps or a slider disagrees…").

---

## [v0.6.4] - 2026-12-10

### Fixed
- Final swarm-verification residuals: touch/pointer CLOSE-then-type in
  the same dispatch batch; deferred pad taps preserved (not discarded)
  when a glide-end fire is mode-guarded; word emission aborts mid-word
  on queue drop; unhandled Ctrl/Alt chords now invalidate typed
  history instead of leaving a stale tail; full-mode deferred taps
  re-project before firing; spawn-window Menu long-holds seeded from
  the true press time.

---


## [v0.6.3] - 2026-12-10

### Fixed
- **Eleven-round swarm review hardening** (branch `fix/swarm-round1`, ~90
  confirmed findings across daemon, OSK, headers, build and docs; each
  round re-verified by independent reviewers until only latent/low
  residuals remained). Highlights:
  - Daemon: first-frame resync after HID (re)open/resume (no phantom
    actions from held buttons); brightness restore can no longer be
    clobbered by firmware defaults or failed captures, with pending-aware
    retry/backoff; OSK peer validation (generation-checked pid/exe,
    duplicate-reject without kicking the incumbent, spawn-window
    toggle-cancel); backend hot-reload no longer strands OSKs.
  - OSK: history transforms read shadow history while commands are queued
    (no text corruption during daemon gaps); chord latches can no longer
    leak through direct sends; replay timestamps unified; mode-toggle
    same-frame fires eliminated; Bksp hold-repeat, live config reload,
    idle/cancel history invalidation; split/full pending-tap deferral
    completed with re-projection at fire time.
  - Headers/build: inflection-aware dictionary contains() (incl. -ie/-ier
    forms), bind_blob invariant validation, brightness UB/cast bounds,
    config duplicate-key retention semantics, vendored xdg-shell,
    installer XDG/failure-mode hardening, docs/version consistency
    checks in `make test`.
- Known residual (accepted): replay virtual-clock oscillation can delay
  repeats by up to ~250ms across batch boundaries (no corruption);
  time-based history invalidation remains the guard for sub-2s
  focus switches (no focus signal exists in-process).

---


## [v0.6.2] - 2026-12-10

### Fixed
- **Hold-to-repeat on the on-screen Bksp key.** Holding a finger/thumb on
  Bksp previously did nothing beyond the single release-tap (the accelerated
  repeat curve existed only on the gamepad X button). A stationary hold past
  320ms now feeds the same 3-stage curve for touch/pad/pointer alike: char
  repeats that accelerate, then whole-word delete on a long hold. Sliding
  off Bksp cancels a pending hold, glide swipes starting on Bksp are
  unaffected, and the release-tap is suppressed if repeats already fired.

---

## [v0.6.1] - 2026-12-10

### Fixed
- **Auto-correct no longer corrupts correctly typed words.** Fast tap-typing
  a full paragraph revealed the space-bar auto-correct silently replacing
  valid words missing from the frequency dictionary (`jumps` -> `jump`,
  `flowing` -> `blowing`). Fixes: `contains()` is now inflection-aware
  (stems: jumps->jump, flowing->flow, typed->type, running->run, tries->try);
  corrections never cross a first-letter change; candidates that are a
  prefix of the typed word (inflections) are never substituted; edit
  distance is capped at 1 (transpositions still correct); and a single
  substitution is only applied between QWERTY-neighbour keys. Real typos
  still correct (`teh`->`the`, `wrold`->`world`, `stean`->`steam`).
  Verified by typing a 188-character paragraph through the on-screen
  keyboard at burst speed: 100% exact, before and after.

---

## [v0.6.0] - 2026-12-10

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
- **One-sided OSK mode** (`osk_one_hand = left|right`, `1Hand` key): compact
  ~640×360 panel (~0.55 height/width like phone keyboards) anchored to one side;
  either trackpad maps the whole panel. `1Hand` cycles Full → Right → Left → Full.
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
  0.6.0; Makefile derives the dist version from it.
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

- **OSK tap reliability at spawn and speed**: input frames are now drained
  sequentially (no coalescing loss of taps queued during busy periods), buffered
  in a bounded ring while the OSK spawns and replayed on connect, and identical
  frames are suppressed in the daemon (change-only + 2/s heartbeat). Rapid
  typing fixes: taps at the grid edge no longer miss the hit-test, and the pad
  cursor snaps to the thumb on press so fast sequential taps don't register the
  previous key. On-device harness: startup trials 0/20 → 20/20, burst taps
  1/10 → 10/10 (pre-fix vs post-fix).
- **SmartBar touch targets**: pills are now 40px tall at non-compact heights (the default 268px compact viewport keeps 24px pills) with
  hit tolerance into the gap above the number row, so finger taps stop falling
  through to the number row.
- **Daemon/OSK review fixes**: OSK-close chord seeding, brightness repeat-gate
  and poll-gap races, uinput batching with desync-close on short writes
  (stuck-key hardening), reconnect state resets, typed-history recorded only on
  successful delivery, symbols-layer Shift scoping, config numeric
  retain-previous on hot-reload.

### Known limitations
- OSK commands are unacknowledged at the protocol level (no ACK/sequence
  redesign), but `KEY_TAP`/`WORD_DELETE` sends that fail during a daemon
  gap are queued in the OSK (cap 128, drop-oldest) and delivered in order
  on reconnect; typed history is recorded at actual delivery time.
  Haptics remain fire-and-forget.
- Plasma-backend OSK toggle tracking is heuristic; builtin is the tested default.
- A tap whose press lands in the very first frame(s) after OSK open counts as
  held-at-open (inherent ambiguity; the daemon streams continuously thereafter).
- One-sided panel sizing on the Gamescope/X11 backend is implemented
  (window resize via `xcb_configure_window`) but still needs verification
  in a live Gaming Mode session.
- The dead `haptics_scroll_step` config key was removed (it was a no-op);
  existing configs containing it are unaffected (the key is ignored).

---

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
