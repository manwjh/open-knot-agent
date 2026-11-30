from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

from .paths import PARTITIONS_CSV


@dataclass(frozen=True)
class Partition:
    name: str
    type: str
    subtype: str
    offset: int
    size: int


def parse_partitions(path: Path = PARTITIONS_CSV) -> list[Partition]:
    rows: list[Partition] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        cols = [p.strip() for p in line.split(",")]
        if len(cols) < 5:
            continue
        name, ptype, subtype, off_s, size_s = cols[:5]
        rows.append(
            Partition(
                name=name,
                type=ptype,
                subtype=subtype,
                offset=int(off_s, 0),
                size=int(size_s, 0),
            )
        )
    return rows


def partition_named(name: str) -> Partition:
    for part in parse_partitions():
        if part.name == name:
            return part
    raise KeyError(name)


def flash_regions() -> dict[str, Partition]:
    return {
        "nvs": partition_named("nvs"),
        "app": partition_named("factory"),
        "knotfs": partition_named("knotfs"),
    }
