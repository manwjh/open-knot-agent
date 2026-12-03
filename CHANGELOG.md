# Changelog

All notable changes to this project are documented here. The project follows
semantic versioning from the 0.6 line; the K10 is the reference board.

## [Unreleased]

### Changed

- The project and repository are renamed to **open_muse_agent**. The core stays
  `knot-core`, the board `knot-k10`, and the agent is still Knot.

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
