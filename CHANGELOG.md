# Changelog

All notable changes to this project are documented here. The project follows
semantic versioning from the 0.6 line; the K10 is the reference board.

## [Unreleased]

### Changed

- A short is the ear on every page, the meeting page included: a closed ear
  starts or resumes the take, and an open one pauses it. A never ends a
  meeting - only B long does. B short stays the meeting page's own pause and
  resume.
- The ended page now names A or B long as the gestures that start the next
  meeting, and refuses both until its summary has landed, so the page is not
  cleared while the summary is still being written.

## [0.7.2] - 2026-12-03

### Changed

- Removed the dithered outer halo ring from the clock. The breath, blink, star
  twinkle and three orbiters stay; the face is black around the companion.

## [0.7.1] - 2026-12-03

### Added

- The clock companion is alive: it breathes, blinks, twinkles its antenna star,
  and three small orbiters circle it. A new minute flashes the hour warm; a
  speaking turn opens the mouth; listening puts an ice catchlight in the eyes.
- The clock asks the presenter for a 50 ms cadence (20 fps), while every other
  page keeps its quiet 100 ms tempo. Only the changed strips are transferred.

## [0.7.0] - 2026-12-03

### Changed

- The project and repository are renamed to **open_muse_agent**. The core stays
  `knot-core`, the board `knot-k10`, and the agent is still Knot.
- The UI palette is now the Muse language: OLED black, warm cream, ice blue,
  butter, coral and blush, with a near-black navigation band. The old mint
  accent, deep-green bar and orange brand mark are gone.
- The boot picture has a new original companion mark and the name
  `open_muse_agent`, with the tagline `a little agent, everywhere`.
- The K10 boots into the clock instead of the terminal. A cable `app tui` still
  opens the agent page directly.

### Added

- A full-bleed clock: the companion centred, the hour in the top-right, the date
  under it, the nearest next event, and two honest key hints (`A TALK`,
  `B MUTE`). It skips the navigation and status rows and draws its own four
  corner facts.
- On the clock, B short with nothing in flight toggles the mouth; a turn in
  flight still wins and cancels.

## [0.6.2] - 2026-11-30

### Added

- On the agent page, a single B press with nothing in flight toggles the mouth:
  answers spoken or text. The switch is the one the translate page's B and the
  navigation row's speaker icon already use; a turn in flight still wins and B
  interrupts it, so the gesture cannot mute the board by accident.

### Changed

- The key documentation now states the idle meaning of B short, and the
  glossary's voice-switch entry names the mouth override.

## [0.6.1] - 2026-11-30

### Fixed

- `POST /api/image` no longer panics the board. The HTTP task runs on a PSRAM
  stack here, and LittleFS disables the flash cache while it reads or writes;
  the first directory call tripped ESP-IDF's
  `esp_task_stack_is_sane_cache_disabled` assert. The body is now read by the
  HTTP task and written by a short-lived worker with an internal stack.

## [0.6.0] - 2026-11-30

### Added

- First clean export of `knot-agent-core` and the K10 board: the core, the
  ESP-IDF project, the host suite, the source invariants and the English
  documentation.
- Apache-2.0 license, third-party notices, host CI, and a provenance record of
  the import.

### Removed

- The board-level black-box harness, the tools service, the site-content CLI,
  dated design notes, audits and per-machine debug material are not part of
  this repository. The host C suite stays in `knot-core/tests/`; the
  source-level invariants moved to `knot-core/tests/python/`.
