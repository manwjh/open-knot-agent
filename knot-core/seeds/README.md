# Prompt seeds

Markdown here is the **edit surface** for text that ships in the **firmware
build** (`tools/embed-seeds.py` → `seed_data.c`). At runtime the board keeps
**real files** under `prompt/` on **internal flash** (`/flash`):

| Repository file | On flash | In system message | Runtime source |
| --- | --- | --- | --- |
| `prompt/SOUL.md` | `prompt/SOUL.md` | Yes | Seed when missing/empty; then disk |
| `prompt/AGENTS.md` | `prompt/AGENTS.md` | Yes | Same |
| `prompt/USER.md` | `prompt/USER.md` | Yes if non-empty | Same |
| `prompt/env.md` | `prompt/env.md` | Yes, first | Board half + core half → settle to disk |
| `prompt/skills.md` | `prompt/skills.md` | Yes if any skills | Scan → settle |
| `prompt/tools.md` | `prompt/tools.md` | No (HTTP `tools` only) | Header embed + render → settle |

Caps: `SOUL.md` 2048 B, `AGENTS.md` 4096 B, `USER.md` 2048 B (8192 B shared);
`env.md` 11264 B; tool JSON 5888 B on the wire.

## The environment block is two files

`env.md` is assembled from two seeds at build time, in this order:

| Half | File | What it holds |
| --- | --- | --- |
| Hardware | `boards/<board>/seeds/prompt/env.md` | The board's identity line, panel, mounts, keys, sound |
| Mechanism | `knot-core/seeds/prompt/env.md` | That a picture exists, volume layout, schedule, memory, a turn |

The host build passes its own hardware half
(`knot-core/platform/host/seeds/prompt/env.md`); every firmware build passes the
half of the project it is compiling.

Rules for the hardware half:

1. **The first line is the identity.** One sentence on one line, however long,
   naming the chip, the glass and what the board can hear and speak with.
   `board op profile` answers with exactly this line, read from the assembled
   block: the model's belief and the board's answer are the same bytes, so there
   is no second copy to drift. Wrapping the sentence loses everything after the
   first line, and the build refuses a first line that does not end with a full
   stop.
2. **Facts, not mechanisms.** The panel's size, the mounts, the keys and the sound
   belong here. The core's `env.md` says a picture exists and how a turn is shaped.
   How a picture is drawn belongs to the `screen` tool's script description: that
   is what the model reads in order to call, and it is not on the standing prompt.
3. **Say what is there.** A board lists the peripherals it has. A switched-off
   peripheral is simply absent from the file: its tool row is absent too, and a
   sentence about it would teach the model to offer what cannot answer.
4. **No pins, no baud rates, no partition names.** Those live in
   `knot_board_config.h`, where a person wiring a board reads them.

## Export (host)

```sh
python3 tools/prompt-sync.py --port /dev/cu.usbserial-XXXX export --out ./prompt-export
python3 tools/prompt-sync.py list
```

`pull` is an alias for `export`. There is **no push**: change seeds, rebuild,
flash; use `board op reload` after skill changes for derived files.

Factory `knotfs` images stage the **internal** dirs (`prompt/`, `skills/`,
`notes/`, `memory/`) and policy seeds; **TF** dirs (`voice/`, `inbox/`,
`session/`, `tmp/`) appear at boot or after `format sd`. See
`tools/device-flash.py` (`knotfs` stage/build/flash/erase).

After editing seeds:

```sh
make          # host
# or idf.py build for ESP32
```

## What not to put in seeds

- Do not list skill names in `skills.md` — the roster is derived from `skills/`.
- Do not paste tool JSON into `tools.md` — only the markdown preamble; JSON is rendered.
- Do not name a board in the core's `env.md` — that sentence belongs to the hardware half.
