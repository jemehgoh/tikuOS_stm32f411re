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

    # --- external activation RAM (relocatable pool id 1) -------------------

    EXT_FLAGS = 0x01020201      # RELOC, ACTIV, WRITE, id 1

    def _with_ext_pool(self, ext_ram: int = 4096, pool_size: int = 4096,
                       flags: int = EXT_FLAGS, dst: int = 0,
                       pool: int = 0, second: int | None = None) -> bytes:
        """The deployed image with descriptor `pool` (a SRAM RESET pool)
        turned into an external RAM pool and rt_ctx.ext_ram_sz set."""
        image = bytearray(self.image)
        words = struct.unpack_from("<26I", image, 0)
        mask = 0x0FFFFFFF
        data_data = words[4] & mask
        table = data_data + (words[11] & mask)
        ctx_at = data_data + (words[25] & mask)
        struct.pack_into("<I", image, ctx_at + 32, ext_ram)
        struct.pack_into("<4I", image, table + 20 * pool + 4,
                         flags, 0, dst, pool_size)
        if second is not None:
            struct.pack_into("<4I", image, table + 20 * second + 4,
                             flags, 0, dst, pool_size)
        return bytes(image)

    def test_deployed_model_needs_no_external_ram(self) -> None:
        self.assertEqual(relpack.ext_ram_size(self.image), 0)
        self.assertEqual(relpack.validate(self.image)["ext_ram_bytes"], 0)

    def test_external_ram_pool_is_accepted(self) -> None:
        image = self._with_ext_pool()
        self.assertEqual(relpack.ext_ram_size(image), 4096)
        self.assertEqual(relpack.validate(image)["ext_ram_bytes"], 4096)
        # The adapter rounds the pool up to 32 B and the model's size to 8 B.
        relpack.validate(self._with_ext_pool(ext_ram=4096, pool_size=4065))

    def test_external_ram_size_is_rounded_to_eight(self) -> None:
        self.assertEqual(
            relpack.ext_ram_size(self._with_ext_pool(ext_ram=4090,
                                                     pool_size=4064)), 4096)

    def test_bad_external_ram_pools_are_rejected(self) -> None:
        cases = (
            ("read-only", dict(flags=0x01020101), "writable activations"),
            ("params dtype", dict(flags=0x01010201), "writable activations"),
            ("fixed address", dict(dst=0x90000000), "no fixed address"),
            ("pool over ext_ram_sz", dict(ext_ram=4096, pool_size=4097),
             "needs 4128 B"),
            ("ext_ram_sz zero", dict(ext_ram=0), "asks for 0 B"),
            ("two pools", dict(second=1), "more than one"),
            ("id 2", dict(flags=0x01020202), "ID 2 is unsupported"),
        )
        for label, kwargs, message in cases:
            with self.subTest(label):
                with self.assertRaisesRegex(ValueError, message):
                    relpack.validate(self._with_ext_pool(**kwargs))

    def test_external_ram_without_a_pool_is_rejected(self) -> None:
        image = bytearray(self.image)
        words = struct.unpack_from("<26I", image, 0)
        ctx_at = (words[4] & 0x0FFFFFFF) + (words[25] & 0x0FFFFFFF)
        struct.pack_into("<I", image, ctx_at + 32, 4096)
        with self.assertRaisesRegex(ValueError, "no external activation pool"):
            relpack.validate(bytes(image))

    def test_external_ram_limit(self) -> None:
        image = self._with_ext_pool(ext_ram=4096, pool_size=4096)
        self.assertEqual(relpack.validate(image, max_ext_ram=4096)
                         ["ext_ram_bytes"], 4096)
        with self.assertRaisesRegex(ValueError, "4096 B of external RAM.*"
                                                "at most 4095 B"):
            relpack.validate(image, max_ext_ram=4095)
        with self.assertRaisesRegex(ValueError, "at most 0 B"):
            relpack.validate(image, max_ext_ram=0)
        self.assertEqual(relpack.DEFAULT_MAX_EXT_RAM, 3 * 1024 * 1024)

    def test_manifest_records_external_ram(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            manifest = self._run_cli(directory)
            header = (Path(directory) / "tiku_n6_model_manifest.h").read_text()
        self.assertEqual(manifest["ext_ram_bytes"], 0)
        self.assertIn("TIKU_NPU_MODEL_EXT_RAM_BYTES 0U", header)

    def test_cli_external_ram_manifest_and_limit(self) -> None:
        image = self._with_ext_pool(ext_ram=4096, pool_size=4096)
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "ext.bin"
            source.write_bytes(image)
            output_root = Path(directory) / "out"
            header = Path(directory) / "manifest.h"
            command = [sys.executable, str(SCRIPT), str(source),
                       "--output-root", str(output_root), "--name", "ext.bin",
                       "--manifest-header", str(header)]
            subprocess.run(command, cwd=ROOT, check=True,
                           stdout=subprocess.DEVNULL)
            manifest = json.loads(
                (output_root / "ext.bin.manifest.json").read_text())
            self.assertEqual(manifest["ext_ram_bytes"], 4096)
            self.assertIn("TIKU_NPU_MODEL_EXT_RAM_BYTES 4096U",
                          header.read_text())
            refused = subprocess.run(command + ["--max-ext-ram", "0"],
                                     cwd=ROOT, capture_output=True, text=True)
            self.assertNotEqual(refused.returncode, 0)
            self.assertIn("at most 0 B", refused.stderr)

    def test_slot_overflow_is_rejected(self) -> None:
        with mock.patch.object(relpack, "OSPI_MODEL_BYTES",
                               len(self.image) - 1):
            with self.assertRaisesRegex(ValueError, "raw N6 model slot"):
                relpack.validate(self.image)


if __name__ == "__main__":
    unittest.main()
