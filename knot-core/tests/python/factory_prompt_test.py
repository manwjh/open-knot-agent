"""Factory knotfs image: internal dirs and policy seeds on prompt/."""

import sys
import tempfile
import unittest
from pathlib import Path

KNOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(KNOT / "tools"))

from knotlib.factory_volume import stage_factory_tree  # noqa: E402
from knotlib.prompt_parts import FACTORY_DIRS, POLICY_SEED_VOLUMES  # noqa: E402


class FactoryStageTest(unittest.TestCase):
    def test_internal_tree_and_policy_seeds(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            stage_factory_tree(root)
            for rel in FACTORY_DIRS:
                self.assertTrue((root / rel).is_dir(), rel)
            for vol in POLICY_SEED_VOLUMES:
                path = root / vol
                self.assertTrue(path.is_file(), vol)


if __name__ == "__main__":
    unittest.main()
