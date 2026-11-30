from __future__ import annotations

import shutil
from pathlib import Path

from .paths import SEED_DIR
from .prompt_parts import FACTORY_DIRS, POLICY_SEED_VOLUMES


def stage_factory_tree(out_dir: Path) -> None:
    """Internal knotfs tree: dirs on flash and policy seeds under prompt/."""
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True)

    for rel in FACTORY_DIRS:
        (out_dir / rel).mkdir(parents=True, exist_ok=True)

    for vol in POLICY_SEED_VOLUMES:
        dest = out_dir / vol
        dest.parent.mkdir(parents=True, exist_ok=True)
        name = dest.name
        src = SEED_DIR / name
        if src.is_file():
            shutil.copy2(src, dest)

    (out_dir / ".volume").write_text("factory\n", encoding="ascii")
