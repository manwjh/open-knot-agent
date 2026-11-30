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
