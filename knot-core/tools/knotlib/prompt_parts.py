"""Prompt parts: repository seeds, on-flash volume paths, embed-seeds metadata."""

from __future__ import annotations

from pathlib import Path

from .paths import BOARD_SEED_DIR, SEED_DIR

PARTS: dict[str, dict[str, str]] = {
    "soul": {"seed": "SOUL.md", "volume": "prompt/SOUL.md", "kind": "policy"},
    "agents": {"seed": "AGENTS.md", "volume": "prompt/AGENTS.md", "kind": "policy"},
    "user": {"seed": "USER.md", "volume": "prompt/USER.md", "kind": "policy"},
    "env": {"seed": "env.md", "volume": "prompt/env.md", "kind": "embed"},
    "skills": {"seed": "skills.md", "volume": "prompt/skills.md", "kind": "derived"},
    "tools": {"seed": "tools.md", "volume": "prompt/tools.md", "kind": "derived"},
}

ALIASES: dict[str, tuple[str, ...]] = {
    "policy": ("soul", "agents", "user"),
}

# The internal half of the tree `knot_card_init` builds (parents before children):
# the card's folders are made on the card when one answers, so an image on flash
# would only carry empty ones.
FACTORY_DIRS: tuple[str, ...] = (
    "prompt",
    "skills",
    "notes",
    "memory",
    "beat",
)

KNOT_ENV_MAX = 4096

# The environment block is two files of this name: the board says what it is and
# what is soldered to it, the core says how the agent behaves. The build puts the
# board's half first, so its first line is the identity the model reads - and the
# line `board op profile` answers with, since it reads the assembled block rather
# than a second copy of the sentence.
ENV_SEED = "env.md"

# Embedded policy paths (build → seed_data.c), same order as firmware POLICY[].
POLICY_SEED_VOLUMES: tuple[str, ...] = (
    "prompt/SOUL.md",
    "prompt/AGENTS.md",
    "prompt/USER.md",
)

EMBED_NAMES: tuple[tuple[str, str], ...] = (
    ("env", "env.md"),
    ("skills_header", "skills.md"),
    ("tools_header", "tools.md"),
)


def seed_path(part: str) -> Path:
    return SEED_DIR / PARTS[part]["seed"]


def hardware_seed_path() -> Path:
    """The board's half of the environment block."""
    return BOARD_SEED_DIR / ENV_SEED


def resolve_parts(names: list[str]) -> list[str]:
    out: list[str] = []
    for name in names:
        key = name.lower()
        if key in ALIASES:
            out.extend(ALIASES[key])
        elif key in PARTS:
            out.append(key)
        else:
            raise SystemExit(f"unknown part {name!r}; say one of: {', '.join(PARTS)}")
    seen: set[str] = set()
    ordered: list[str] = []
    for key in out:
        if key not in seen:
            seen.add(key)
            ordered.append(key)
    return ordered
