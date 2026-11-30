# Host tools

Scripts that talk to a board or prepare what ships on it: this directory runs
and services the device.

## Layout

| Path | Role |
| --- | --- |
| `knotlink/` | Knot Link Protocol: frames, serial/TCP, session (`doc/link.md`) |
| `knotlib/` | Shared constants and helpers (prompt parts, flash layout, fs over the link) |
| `_runtime.py` | Puts `tools/` on `sys.path` so imports work from any working directory |

## Board over the cable

| Script | Purpose |
| --- | --- |
| `provision.py` | `get` / `set` / `reset` / `ap` / `call` / `wipe` / `format` |
| `status.py` | Wi-Fi, clock, heap; optional scan and tool probes |
| `chat.py` | Tk window: one question, streaming answer |
| `prompt-sync.py` | Export on-flash prompt files from the board (`export` / `pull`); no push |
| `logo-sync.py` | Push or pull `logo.hex`, the boot mark on the volume |

## Flash and factory

| Script | Purpose |
| --- | --- |
| `device-flash.py` | Split workflow: app, firmware, `knotfs` (stage/build/flash/erase), NVS, factory |

See [the partition map](../../boards/k10/partitions.csv) and `device-flash.py` (`knotfs`).
The board a command talks to is `boards/$KNOT_BOARD`, `k10` by default.

## Build-time generators

| Script | Output |
| --- | --- |
| `embed-seeds.py` | `seed_data.c` from the core's seeds and the board's `seeds/prompt/env.md` |
| `gen-splash-logo.py` | Built-in boot bitmap in `src/view/`; the volume file is `logo-sync.py` |
| `gen-view-font.py` | Glyph tables for the panel |

## Bench

| Script | Purpose |
| --- | --- |
| `sse_stub.py` | Local OpenAI-shaped SSE server for TLS/stream tests |

For HTTP and realtime speech-service probes, point the board at any service
that implements the `/v1/tools` PCM and event contract; the base URL is a
provisioned setting, not a compile constant.

Run from the repository root; every tool locates the repository from its own path, so
the working directory does not matter:

```sh
python3 knot-core/tools/status.py --port /dev/cu.usbserial-*
python3 knot-core/tools/device-flash.py layout
```
