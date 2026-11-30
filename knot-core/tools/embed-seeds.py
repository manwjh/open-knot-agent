#!/usr/bin/env python3
"""Write seed_data.c from the prompt seeds (build artifact, not hand-edited).

The environment block is assembled here from two files: the board's hardware
half, then the core's mechanisms. The board's half comes first because its first
line is the identity the model reads.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

from _runtime import install

install()

from knotlib.paths import SEED_DIR
from knotlib.prompt_parts import (
    EMBED_NAMES,
    ENV_SEED,
    KNOT_ENV_MAX,
    POLICY_SEED_VOLUMES,
    hardware_seed_path,
)


def c_array(data: bytes, sym: str) -> str:
    lines = [f"static const unsigned char {sym}[] = {{"]
    row: list[str] = []
    for b in data:
        row.append(str(b))
        if len(row) == 16:
            lines.append("    " + ", ".join(row) + ",")
            row = []
    if row:
        lines.append("    " + ", ".join(row) + ",")
    lines.append("};")
    return "\n".join(lines)


def c_string(data: bytes) -> str:
    """One C string literal, octal-escaped.

    Octal escapes are at most three digits and self-terminating, so a byte that
    happens to be followed by a hexadecimal letter cannot run into it the way
    `\\x80abc` would.
    """
    out: list[str] = ['"']
    for b in data:
        if b == 0x22:
            out.append('\\"')
        elif b == 0x5C:
            out.append("\\\\")
        elif b == 0x0A:
            out.append("\\n")
        elif 0x20 <= b < 0x7F:
            out.append(chr(b))
        else:
            out.append(f"\\{b:03o}")
    out.append('"')
    return "".join(out)


def read_md(path: Path) -> bytes:
    raw = path.read_bytes()
    if len(raw) == 0:
        return raw
    if not raw.endswith(b"\n"):
        raw += b"\n"
    return raw


# A skill ships as a directory with one SKILL.md: seeds/skills/<name>/SKILL.md.
SKILL_SEED_ROOT = SEED_DIR.parent / "skills"


def skill_seed_rows() -> list[tuple[str, str, bytes]]:
    """One (path, dir, bytes) per seeds/skills/<name>/SKILL.md, in name order."""
    rows: list[tuple[str, str, bytes]] = []
    if not SKILL_SEED_ROOT.is_dir():
        return rows
    for d in sorted(SKILL_SEED_ROOT.iterdir()):
        if not d.is_dir():
            continue
        sk = d / "SKILL.md"
        if not sk.is_file():
            continue
        raw = read_md(sk)
        if raw:
            rows.append((f"skills/{d.name}/SKILL.md", f"skills/{d.name}", raw))
    return rows


def environment_block(hardware: Path) -> bytes:
    """The board's half in front of the core's, with one blank line between."""
    board = read_md(hardware)
    core = read_md(SEED_DIR / ENV_SEED)

    if not board:
        raise SystemExit(f"{hardware} is empty: it carries the board's identity line")
    if not core:
        raise SystemExit(f"{SEED_DIR / ENV_SEED} is empty: it carries the mechanisms")

    # `board op profile` answers the first line, so the identity has to end on the
    # line it starts on. A wrapped sentence would be answered with its first half.
    identity = board.split(b"\n", 1)[0]
    if not identity.endswith(b"."):
        raise SystemExit(
            f"{hardware}: the first line is the board's identity and must be one "
            "complete sentence; it ends without a full stop, which is what wrapping it costs"
        )

    if not board.endswith(b"\n\n"):
        board = board.rstrip(b"\n") + b"\n\n"
    return board + core


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument(
        "--hardware",
        type=Path,
        default=None,
        help="the board's half of the environment block (default: the board project)",
    )
    args = parser.parse_args()

    hardware = args.hardware or hardware_seed_path()

    blocks: list[str] = []
    entries: list[str] = []

    for vol_path in POLICY_SEED_VOLUMES:
        src = SEED_DIR / Path(vol_path).name
        raw = read_md(src)
        sym = vol_path.replace("/", "_").replace(".", "_").upper()
        if raw:
            blocks.append(c_array(raw, f"SEED_{sym}"))
            entries.append(
                f'    {{ "{vol_path}", (const char *)SEED_{sym}, sizeof SEED_{sym} }},'
            )
        else:
            entries.append(f'    {{ "{vol_path}", "", 0 }},')

    embed_funcs: list[str] = []
    for name, filename in EMBED_NAMES:
        if name == "env":
            raw = environment_block(hardware)
            if len(raw) > KNOT_ENV_MAX:
                print(
                    f"{hardware} plus {SEED_DIR / ENV_SEED} is {len(raw)} B, "
                    f"past {KNOT_ENV_MAX} B",
                    file=sys.stderr,
                )
                return 1

            blocks.append(
                "/* The environment block: the board's half, then the core's. */\n"
                f"static const char EMBED_ENV[] = {c_string(raw)};\n\n"
                "_Static_assert(sizeof EMBED_ENV - 1 <= KNOT_ENV_MAX,\n"
                '               "the environment block must fit the prompt frame");'
            )
            embed_funcs.append(
                """const char *knot_embed_env(void)
{
    return EMBED_ENV;
}

size_t knot_embed_env_len(void)
{
    return sizeof EMBED_ENV - 1;
}
"""
            )
            continue

        raw = read_md(SEED_DIR / filename)
        sym = f"EMBED_{name.upper()}"
        blocks.append(c_array(raw, sym))
        embed_funcs.append(
            f"""const char *knot_embed_{name}(void)
{{
    return (const char *){sym};
}}

size_t knot_embed_{name}_len(void)
{{
    return sizeof {sym};
}}
"""
        )

    skill_blocks: list[str] = []
    skill_entries: list[str] = []
    for path, d, raw in skill_seed_rows():
        sym = "SKILL_" + path.replace("/", "_").replace(".", "_").upper()
        skill_blocks.append(c_array(raw, sym))
        skill_entries.append(
            f'    {{ "{path}", "{d}", (const char *){sym}, sizeof {sym} }},'
        )

    if skill_entries:
        skill_rows = chr(10).join(skill_entries)
        skill_count = str(len(skill_entries))
    else:
        skill_rows = "    { NULL, NULL, NULL, 0 },"
        skill_count = "0"

    text = f"""/* Generated by tools/embed-seeds.py. Edit the seeds, never this file. */

#include "knot/config.h"
#include "knot/seeds.h"

{chr(10).join(blocks + skill_blocks)}

const knot_prompt_seed_t knot_prompt_seeds[] = {{
{chr(10).join(entries)}
}};

const size_t knot_prompt_seed_count = sizeof knot_prompt_seeds / sizeof knot_prompt_seeds[0];

const knot_skill_seed_t knot_skill_seeds[] = {{
{skill_rows}
}};

const size_t knot_skill_seed_count = {skill_count};

{chr(10).join(embed_funcs)}
"""
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
