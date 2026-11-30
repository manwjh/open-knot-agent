import os
from pathlib import Path

KNOT_ROOT = Path(__file__).resolve().parents[2]
REPO_ROOT = KNOT_ROOT.parent
SEED_DIR = KNOT_ROOT / "seeds" / "prompt"

# A board is a project under `boards/`, named for the hardware it adapts rather
# than the firmware it runs - every project there runs this agent, so only the
# hardware tells two of them apart. Which one a command talks to is the
# invocation's business, not a property of the core's directory tree.
BOARD = os.environ.get("KNOT_BOARD", "k10")
IDF_PROJECT = REPO_ROOT / "boards" / BOARD
if not IDF_PROJECT.is_dir():
    raise SystemExit(f"no board project at {IDF_PROJECT}; set KNOT_BOARD to a name under boards/")
BOARD_SEED_DIR = IDF_PROJECT / "seeds" / "prompt"
PARTITIONS_CSV = IDF_PROJECT / "partitions.csv"

# fstool.c TEXT_LEN (512 B buffer): at most 511 decoded UTF-8 bytes land in `text`.
# knot_arg_text rejects when the JSON string token for `text` is >= 512 bytes, and
# `\n` / `\t` / quotes in the body count as two in that token — not one in the file.
FS_PAGE = 511
FSTOOL_JSON_TEXT_CAP = 512
