"""Release packaging checks; run with python -m unittest discover -s scripts/ci."""

import tempfile
import unittest
from pathlib import Path

from collect_release import ASSETS, collect


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.artifacts = self.root / "artifacts"
        self.output = self.root / "dist"
        for name, (_, extension, _) in ASSETS.items():
            directory = self.artifacts / name
            directory.mkdir(parents=True)
            filename = "Debug.elf" if name == "Debug.elf" else "Moonlight-Switch" + extension
            (directory / filename).write_bytes(name.encode())
        (self.artifacts / "Moonlight-switch-build-logs").mkdir()

    def test_switch1_assets_and_debug_symbols(self):
        assets = collect("v1.6.0", self.artifacts, self.output)
        self.assertEqual(len(assets), 2)
        self.assertEqual(len({asset.name for asset in assets}), 2)
        self.assertEqual(
            (self.output / "Moonlight-Switch1-v1.6.0.nro").read_bytes(),
            b"Moonlight-Switch.nro",
        )
        self.assertEqual(
            (self.output / "Moonlight-Switch1-v1.6.0-Debug.elf").read_bytes(),
            b"Debug.elf",
        )

    def test_rejects_non_release_tags(self):
        for tag in ("v1", "1.6.0", "v1.6.0-rc1", "v1.6.0/other"):
            with self.subTest(tag=tag), self.assertRaises(ValueError):
                collect(tag, self.artifacts, self.output)
        self.assertFalse(self.output.exists())

    def test_requires_switch_debug_symbols(self):
        (self.artifacts / "Debug.elf" / "Debug.elf").unlink()
        with self.assertRaisesRegex(ValueError, "file count in Debug.elf"):
            collect("v1.6.0", self.artifacts, self.output)
        self.assertFalse(self.output.exists())

    def test_requires_complete_build_set(self):
        (self.artifacts / "Debug.elf").rename(self.root / "missing")
        with self.assertRaisesRegex(ValueError, "missing artifacts:.*Debug.elf"):
            collect("v1.6.0", self.artifacts, self.output)

    def test_rejects_unexpected_platform_artifacts(self):
        extra = self.artifacts / "Moonlight-Switch2"
        extra.mkdir()
        (extra / "Moonlight.zip").write_bytes(b"zip")
        with self.assertRaisesRegex(ValueError, "Unexpected artifacts:.*Moonlight-Switch2"):
            collect("v1.6.0", self.artifacts, self.output)
        self.assertFalse(self.output.exists())

    def test_refuses_to_overwrite_assets(self):
        self.output.mkdir()
        asset = self.output / "Moonlight-Switch1-v1.6.0-Debug.elf"
        asset.write_bytes(b"keep")
        with self.assertRaisesRegex(ValueError, "already exists"):
            collect("v1.6.0", self.artifacts, self.output)
        self.assertEqual(list(self.output.iterdir()), [asset])
        self.assertEqual(asset.read_bytes(), b"keep")


if __name__ == "__main__":
    unittest.main()
