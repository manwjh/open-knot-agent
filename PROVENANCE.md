# Provenance

This repository is a clean export of the `knot-agent-core` work that grew inside
the private `xknot-eco-hardware` tree.

- Source repository: `xknot-eco-hardware`
- Source commit: `137edc4` (`v0.6.0`, 2026-11-30)
- Export method: `git archive v0.6.0`, then the pruning, rename and English pass
  described below.
- History: this repository starts from a fresh initial commit. The private
  history, branches and per-machine material are deliberately not carried over.

## What changed from the source tree

- The board directory was renamed `boards/xknot-k10` -> `boards/k10`, and the
  CMake project `xknot_k10` -> `knot_k10`.
- The board-level black-box test harness (`knot-core/tester/`) was removed. The
  host C suite stays in `knot-core/tests/`; the source-level invariants that used
  to live in `tester/l0/` moved to `knot-core/tests/python/`.
- The service (`xknot_tools_api/`), the site-content CLI (`tools/xknot_agent/`),
  dated design notes, audits and per-machine debug material were removed.
- The Chinese translation pages and the internal design drafts were removed; the
  English pages are the source, and the runtime Chinese input lexicon stays in
  `knot-core/src/app/pagecmd.c` as data.
- The prompt seeds and all repository prose were rewritten in English.

The `v0.6.0` tag and commit in the source repository remain the reference point
for the import; this file records the boundary so a future sync can diff against
it.

## Post-export changes

These landed in this repository after the export and are not in `137edc4`:

- `boards/k10/main/web.c`: an uploaded image is now stored by a short-lived
  worker with an internal stack. The `/api/image` route used to call LittleFS
  from the HTTP task, whose stack is PSRAM on this board; the first flash
  operation tripped ESP-IDF's `esp_task_stack_is_sane_cache_disabled` assert and
  panicked. The fix keeps the HTTP task on the socket and gives the write to the
  worker. It is a candidate for the next upstream commit.
- `knot-core/src/app/app_agent.c`: on the agent page, B short with nothing in
  flight now toggles the global mouth switch (the one the translate page's B and
  the navigation row's speaker icon already use); a turn in flight still wins
  and cancels. Version 0.6.2.

Both changes are upstream in `xknot-eco-hardware` now: `07bcb95` (`v0.6.1`) and
`18b370d` (`v0.6.2`). The import source remains `137edc4` / `v0.6.0`; a future
sync can diff the four commits.

The 0.7.0 visual identity - the Muse-inspired palette, the original Momo boot
mark and the full-bleed clock - and the 0.7.1 idle animation are changes in
this repository, not in `137edc4`, and are not upstream in the private tree
yet. It uses no Meta assets;
the companion is original and the digits are stroked for this face.
