"""Host-side acceptance tests for the STM32N6 raw model packager."""

from __future__ import annotations

import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import stm32n6_relpack as relpack


ROOT = Path(__file__).resolve().parents[2]
MODEL = ROOT / "data" / "npu" / "network_rel.bin"
SCRIPT = ROOT / "tools" / "npu" / "stm32n6_relpack.py"


class RawRelpackTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.image = MODEL.read_bytes()

    def test_validation_reports_raw_length_and_crc(self) -> None:
        metadata = relpack.validate(self.image)
        self.assertEqual(self.image[:4], struct.pack("<I", relpack.MAGIC))
        self.assertEqual(metadata["bytes"], len(self.image))
        self.assertEqual(metadata["crc32"], relpack.crc32(self.image))

    def test_cli_preserves_raw_bytes_and_emits_manifests(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            output_root = Path(directory) / "data" / "npu"
            header = Path(directory) / "tiku_n6_model_manifest.h"
            subprocess.run(
                [sys.executable, str(SCRIPT), str(MODEL),
                 "--output-root", str(output_root), "--name", "network_rel.bin",
                 "--manifest-header", str(header)],
                cwd=ROOT, check=True)

            self.assertEqual((output_root / "network_rel.bin").read_bytes(),
                             self.image)
            manifest = json.loads(
                (output_root / "network_rel.bin.manifest.json").read_text())
            self.assertEqual(manifest["storage"], "raw-slot")
            self.assertEqual(manifest["raw_offset"], 0)
            self.assertEqual(manifest["payload_offset"], 0)
            self.assertIsNone(manifest["file_params_ptr"])
            self.assertEqual(manifest["bytes"], len(self.image))
            self.assertEqual(manifest["crc32"], relpack.crc32(self.image))
            self.assertIn("TIKU_NPU_MODEL_FILE_PARAMS_PTR 0U",
                          header.read_text())

    def _run_cli(self, directory: str, *extra: str) -> dict:
        output_root = Path(directory) / "data" / "npu"
        header = Path(directory) / "tiku_n6_model_manifest.h"
        subprocess.run(
            [sys.executable, str(SCRIPT), str(MODEL),
             "--output-root", str(output_root), "--name", "network_rel.bin",
             "--manifest-header", str(header), *extra],
            cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
        return json.loads(
            (output_root / "network_rel.bin.manifest.json").read_text())

    def test_manifest_records_xip_mode_and_sizes(self) -> None:
        xip, copy = relpack.exec_ram_sizes(self.image)
        with tempfile.TemporaryDirectory() as directory:
            manifest = self._run_cli(directory)
        self.assertEqual(manifest["mode"], "XIP")
        self.assertEqual(manifest["exec_ram_xip"], xip)
        self.assertEqual(manifest["exec_ram_copy"], copy)
        # The deployed COCO model, as the firmware reported it on the DK.
        if len(self.image) == 3566072:
            self.assertEqual((xip, copy), (308992, 317400))

    def test_copy_mode_is_recorded(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            manifest = self._run_cli(directory, "--mode", "copy")
        self.assertEqual(manifest["mode"], "COPY")

    def _with_readonly_relocation(self) -> bytes:
        image = bytearray(self.image)
        words = struct.unpack_from("<26I", image, 0)
        rel_start = words[9] & 0x0FFFFFFF
        self.assertLess(rel_start, words[10] & 0x0FFFFFFF,
                        "fixture model has no relocation sites")
        site = struct.unpack_from("<I", image, rel_start)[0]
        struct.pack_into("<I", image, rel_start,
                         relpack.RELOC_FLASH_CLASS | (site & 0x0FFFFFFF))
        return bytes(image)

    def test_readonly_relocation_is_rejected_for_xip(self) -> None:
        image = self._with_readonly_relocation()
        with self.assertRaisesRegex(ValueError, "XIP install would fail"):
            relpack.validate(image)
        self.assertEqual(relpack.validate(image, "copy")["bytes"], len(image))

    def test_zero_working_ram_is_rejected(self) -> None:
        image = bytearray(self.image)
        struct.pack_into("<I", image, 6 * 4,
                         struct.unpack_from("<I", image, 6 * 4)[0] & 0xF0000000)
        with self.assertRaisesRegex(ValueError, "no working RAM"):
            relpack.validate(bytes(image))

    def test_split_image_is_rejected(self) -> None:
        image = bytearray(self.image)
        struct.pack_into("<I", image, 12 * 4, 0)
        with self.assertRaisesRegex(ValueError, "split"):
            relpack.validate(bytes(image))

    def test_slot_overflow_is_rejected(self) -> None:
        with mock.patch.object(relpack, "OSPI_MODEL_BYTES",
                               len(self.image) - 1):
            with self.assertRaisesRegex(ValueError, "raw N6 model slot"):
                relpack.validate(self.image)


if __name__ == "__main__":
    unittest.main()
