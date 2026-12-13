#!/usr/bin/env python3
"""Validate and publish an ST EdgeAI 4.x raw network_rel.bin for TikuOS."""
from __future__ import annotations

import argparse
import json
import pathlib
import struct

MAGIC = 0x4E49424E
HEADER_BYTES = 104
RUNTIME_VERSION = "STEdgeAI 4.0.0 / NetworkRuntime1201"
OSPI_MODEL_OFFSET = 0x00880000
OSPI_SCRATCH_OFFSET = 0x03FFB000
OSPI_MODEL_BYTES = OSPI_SCRATCH_OFFSET - OSPI_MODEL_OFFSET
OSPI_MMAP_BASE = 0x70000000
OSPI_SIZE_BYTES = 0x04000000
RUNTIME_RAM_BASE = 0x34000000
RUNTIME_RAM_BYTES = 0x003C0000
# ST reloc address classes (ll_aton_reloc_network.c, AI_RELOC_*_BASE).
RELOC_CLASS_MASK = 0xF0000000
RELOC_FLASH_CLASS = 0x20000000
RELOC_RAM_CLASS = 0x40000000
LOAD_MODES = ("xip", "copy")
# LL-ATON memory-pool descriptor fields (AI_RELOC_MPOOL_*).
MPOOL_TYPE_RELOC, MPOOL_TYPE_COPY, MPOOL_TYPE_RESET = 1, 2, 3
MPOOL_DTYPE_PARAM, MPOOL_DTYPE_ACTIV, MPOOL_DTYPE_MIXED = 1, 2, 3
MPOOL_DATTR_WRITE = 2
# Relocatable pool ids: 0 is the weights, 1 the external activation RAM.
EXT_RAM_POOL_ID = 1
# External RAM the firmware can place: the ext part of the PSRAM NPU slot
# (TIKU_HSPI_NPU_EXT_BYTES, see npu_ext_psram_plan.md).
DEFAULT_MAX_EXT_RAM = 3 * 1024 * 1024


def round8(value: int) -> int:
    """AI_RELOC_ROUND_UP: round up to 8 bytes."""
    return (value + 7) & ~7


def exec_ram_sizes(image: bytes) -> tuple[int, int]:
    """Working RAM the installer asks for: (XIP, COPY), in bytes.

    Mirrors _npu_reloc_requested_ram_size(): XIP needs the data, GOT and .bss
    (up to bss_end, header word 6); COPY adds the header, text and read-only
    data (up to data_data, word 4).
    """
    mask = 0x0FFFFFFF
    words = struct.unpack_from("<26I", image, 0)
    xip = round8(words[6] & mask)
    return xip, xip + round8(words[4] & mask)


def ext_ram_size(image: bytes) -> int:
    """External RAM the model asks for (rt_ctx.ext_ram_sz), in bytes.

    Mirrors ll_aton_reloc_get_info(): the context sits at data_data plus the
    offset in header word 25, and ext_ram_sz is its word 8 (after state,
    file_addr, ram_addr, rom_addr, cbs, c_name, acts_sz and params_sz), rounded
    up to 8.
    """
    mask = 0x0FFFFFFF
    words = struct.unpack_from("<26I", image, 0)
    ctx_at = (words[4] & mask) + (words[25] & mask)
    if ctx_at + 60 > len(image):
        raise ValueError("ST runtime context exceeds input length")
    return round8(struct.unpack_from("<I", image, ctx_at + 32)[0])


def crc32(data: bytes) -> int:
    """Match tiku_nvm_crc32(): reflected CRC-32, init/final all ones."""
    nib = (
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC,
        0x76DC4190, 0x6B6B51F4, 0x4DB26158, 0x5005713C,
        0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
        0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C,
    )
    crc = 0xFFFFFFFF
    for value in data:
        crc ^= value
        crc = (crc >> 4) ^ nib[crc & 0xF]
        crc = (crc >> 4) ^ nib[crc & 0xF]
    return crc ^ 0xFFFFFFFF


def validate_pool_targets(image: bytes) -> None:
    """Check the memory-pool descriptor table.

    Rejects absolute COPY pools aimed at the read-only OSPI window, and any
    relocatable pool but the weights (id 0) and one writable activation pool
    (id 1, the external RAM), which must agree with rt_ctx.ext_ram_sz.

    "COPY pool" is LL-ATON memory-pool type 2 (filled from the image at
    init), unrelated to the XIP/COPY load mode.
    """
    mask = 0x0FFFFFFF
    words = struct.unpack_from("<26I", image, 0)
    data_data = words[4] & mask
    params_start = words[11] & mask
    at = data_data + params_start
    ext_ram = ext_ram_size(image)
    ext_pool_size = None
    if at > len(image) - 20:
        raise ValueError("ST memory-pool descriptor table exceeds input length")
    for index in range(10):
        desc_at = at + index * 20
        if desc_at > len(image) - 20:
            raise ValueError("ST memory-pool descriptor table is unterminated")
        name, flags, foff, dst, size = struct.unpack_from("<5I", image, desc_at)
        if name == 0 and flags == 0:
            if ext_pool_size is None and ext_ram != 0:
                raise ValueError(
                    f"model asks for {ext_ram} B of external RAM but has no "
                    "external activation pool (relocatable pool id 1)")
            return
        if name == 0 or flags == 0:
            raise ValueError(f"memory-pool {index} has a partial terminator")
        name_at = name & mask
        if name_at >= len(image) or image.find(b"\0", name_at) < 0:
            raise ValueError(f"memory-pool {index} name exceeds input length")
        pool_type = (flags >> 24) & 0xFF
        dtype = (flags >> 16) & 0xFF
        attr = (flags >> 8) & 0xFF
        pool_id = flags & 0xFF
        if pool_type not in (MPOOL_TYPE_RELOC, MPOOL_TYPE_COPY,
                             MPOOL_TYPE_RESET):
            raise ValueError(f"memory-pool {index} has unsupported type {pool_type}")
        if pool_type == MPOOL_TYPE_RELOC and pool_id == EXT_RAM_POOL_ID:
            # Same rules as validate_pool_intervals() in the adapter.
            if (dtype not in (MPOOL_DTYPE_ACTIV, MPOOL_DTYPE_MIXED) or
                    not attr & MPOOL_DATTR_WRITE or dst != 0):
                raise ValueError(
                    f"external RAM pool {index} must be writable activations "
                    f"with no fixed address (dtype {dtype}, attr {attr}, "
                    f"dst 0x{dst:08x})")
            if ext_pool_size is not None:
                raise ValueError("more than one external RAM pool (id 1)")
            ext_pool_size = size
            span = (size + 31) & ~31
            if ext_ram == 0 or span > ext_ram:
                raise ValueError(
                    f"external RAM pool {index} needs {span} B but the model "
                    f"asks for {ext_ram} B (rt_ctx.ext_ram_sz)")
        elif pool_type == MPOOL_TYPE_RELOC and pool_id != 0:
            raise ValueError(
                f"relocatable memory-pool ID {pool_id} is unsupported "
                "(only 0, the weights, and 1, the external RAM)")
        if pool_type == MPOOL_TYPE_COPY:
            span = (size + 31) & ~31
            in_runtime_ram = (RUNTIME_RAM_BASE <= dst <
                              RUNTIME_RAM_BASE + RUNTIME_RAM_BYTES and
                              span <= RUNTIME_RAM_BASE + RUNTIME_RAM_BYTES - dst)
            if not in_runtime_ram:
                location = ("read-only OSPI" if
                            OSPI_MMAP_BASE <= dst < OSPI_MMAP_BASE + OSPI_SIZE_BYTES
                            else "unsupported/non-writable memory")
                raise ValueError(
                    f"COPY pool {index} targets {location} address 0x{dst:08x}; "
                    "regenerate with a writable runtime-RAM destination")
        if foff > len(image) or size > len(image) - foff:
            raise ValueError(f"memory-pool {index} source span exceeds input length")
    raise ValueError("ST memory-pool descriptor table is unterminated")


def validate(image: bytes, mode: str = "xip",
             max_ext_ram: int = DEFAULT_MAX_EXT_RAM) -> dict[str, int]:
    """Check the image can be installed in load mode `mode` (xip or copy) and
    asks for no more than `max_ext_ram` bytes of external RAM."""
    if mode not in LOAD_MODES:
        raise ValueError(f"load mode must be one of {LOAD_MODES}")
    if len(image) < HEADER_BYTES:
        raise ValueError("network_rel.bin is shorter than the ST reloc header")
    if len(image) > OSPI_MODEL_BYTES:
        raise ValueError("network_rel.bin does not fit the raw N6 model slot")
    words = struct.unpack_from("<26I", image, 0)
    if words[0] != MAGIC:
        raise ValueError("input is not an ST network_rel.bin (AI_RELOC_MAGIC)")
    flags = words[1]
    params_offset = words[12]
    if params_offset == 0:
        raise ValueError("split relocatable models are unsupported; use combined output")
    mask = 0x0FFFFFFF
    for name, value in (("text/data", words[4]), ("bss", words[6]),
                        ("rel", words[10])):
        if (value & mask) > len(image):
            raise ValueError(f"ST {name} section exceeds input length")
    rel_start = words[9] & mask
    rel_end = words[10] & mask
    if rel_start > rel_end or rel_end > len(image) or (rel_end - rel_start) % 4:
        raise ValueError("ST relocation section has invalid geometry")
    for at in range(rel_start, rel_end, 4):
        site = struct.unpack_from("<I", image, at)[0]
        site_class = site & RELOC_CLASS_MASK
        if site_class not in (RELOC_FLASH_CLASS, RELOC_RAM_CLASS):
            raise ValueError(f"ST relocation site at 0x{at:x} has invalid address class")
        if (site & mask) > len(image) - 4:
            raise ValueError(f"ST relocation site at 0x{at:x} exceeds input length")
        if mode == "xip" and site_class == RELOC_FLASH_CLASS:
            # _ai_reloc_ram_update() patches a read-only section only once it
            # has been copied to RAM, which XIP does not do.
            raise ValueError(
                f"ST relocation site at 0x{at:x} patches read-only offset "
                f"0x{site & mask:x}; an XIP install would fail "
                "(AI_RELOC_RT_ERR_NOT_SUPPORTED). Package with --mode copy and "
                "build with TIKU_NPU_LOAD_XIP=0 TIKU_NPU_EXEC_PSRAM=0")
    if ((flags >> 28) & 0xF, (flags >> 24) & 0xF) != (8, 0):
        raise ValueError("network_rel.bin was built for an incompatible reloc runtime")
    if not flags & (1 << 21):
        raise ValueError("network_rel.bin lacks LL_ATON_EB_DBG_INFO metadata")
    if not flags & (1 << 22):
        raise ValueError("network_rel.bin is not an asynchronous LL-ATON model")
    exec_xip, exec_copy = exec_ram_sizes(image)
    if exec_xip == 0:
        raise ValueError("ST header reports no working RAM (bss_end is 0)")
    validate_pool_targets(image)
    ext_ram = ext_ram_size(image)
    if ext_ram > max_ext_ram:
        raise ValueError(
            f"model asks for {ext_ram} B of external RAM but at most "
            f"{max_ext_ram} B is allowed (--max-ext-ram; the firmware's limit "
            "is TIKU_HSPI_NPU_EXT_BYTES)")
    return {"bytes": len(image), "crc32": crc32(image), "flags": flags,
            "params_offset": params_offset, "exec_ram_xip": exec_xip,
            "exec_ram_copy": exec_copy,
            "ext_ram_bytes": ext_ram}


def c_array(image: bytes, symbol: str) -> str:
    values = ", ".join(f"0x{b:02x}" for b in image)
    return ("/* Generated by stm32n6_relpack.py; source bytes are unchanged. */\n"
            "#include <stdint.h>\n"
            f"const uint8_t {symbol}[] __attribute__((aligned(8), used)) = {{\n"
            f"    {values}\n}};\n"
            f"const uint32_t {symbol}_len = {len(image)}u;\n")


def manifest_header(metadata: dict[str, int], name: str) -> str:
    """Render the small firmware manifest consumed by the model manager."""
    return ("/* Generated by stm32n6_relpack.py; do not edit manually. */\n"
            "/* The values describe the raw ST image at slot offset zero. */\n"
            "#ifndef TIKU_STM32N6_MODEL_MANIFEST_H_\n"
            "#define TIKU_STM32N6_MODEL_MANIFEST_H_\n\n"
            "#include <stdint.h>\n\n"
            f"#define TIKU_NPU_MODEL_NAME \"{name}\"\n"
            f"#define TIKU_NPU_MODEL_FILE_BYTES {metadata['bytes']}U\n"
            f"#define TIKU_NPU_MODEL_FILE_CRC32 UINT32_C({metadata['crc32']})\n"
            f"#define TIKU_NPU_MODEL_FLAGS UINT32_C({metadata['flags']})\n"
            f"#define TIKU_NPU_MODEL_PARAMS_OFFSET {metadata['params_offset']}U\n"
            f"#define TIKU_NPU_MODEL_EXT_RAM_BYTES {metadata['ext_ram_bytes']}U\n"
            "#define TIKU_NPU_MODEL_FILE_PARAMS_PTR 0U\n\n"
            "#endif /* TIKU_STM32N6_MODEL_MANIFEST_H_ */\n")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("input", type=pathlib.Path)
    parser.add_argument("--output-root", type=pathlib.Path, default=pathlib.Path("data/npu"))
    parser.add_argument("--name")
    parser.add_argument("--raw-image", type=pathlib.Path,
                        help="write the unchanged raw image to this path")
    parser.add_argument("--slot-offset", type=lambda value: int(value, 0),
                        default=OSPI_MODEL_OFFSET,
                        help="physical OSPI slot offset for the manifest")
    parser.add_argument("--c-array", type=pathlib.Path)
    parser.add_argument("--manifest-header", type=pathlib.Path,
                        default=pathlib.Path("arch/stm32n6/tiku_n6_model_manifest.h"),
                        help="write the generated firmware manifest header")
    parser.add_argument("--symbol", default="tiku_npu_network_rel")
    parser.add_argument("--mode", choices=LOAD_MODES, default="xip",
                        help="load mode the firmware installs in "
                             "(TIKU_NPU_LOAD_XIP); xip also rejects relocations "
                             "into read-only sections")
    parser.add_argument("--max-ext-ram", type=lambda value: int(value, 0),
                        default=DEFAULT_MAX_EXT_RAM, metavar="BYTES",
                        help="most external activation RAM the model may ask "
                             "for (default %(default)d, the PSRAM NPU slot's "
                             "ext part); 0 allows none")
    args = parser.parse_args()
    image = args.input.read_bytes()
    try:
        metadata = validate(image, args.mode, args.max_ext_ram)
    except ValueError as err:
        raise SystemExit(f"{args.input}: {err}")
    name = args.name or args.input.name
    if (pathlib.PurePosixPath(name).name != name or "/" in name or
            "\\" in name or '"' in name or "\0" in name or
            not name.endswith(".bin")):
        raise SystemExit("--name must be a single .bin filename")
    if args.slot_offset != OSPI_MODEL_OFFSET:
        raise SystemExit(
            f"--slot-offset must be the production N6 model slot "
            f"0x{OSPI_MODEL_OFFSET:08x}")
    args.output_root.mkdir(parents=True, exist_ok=True)
    raw_destination = args.raw_image or (args.output_root / name)
    raw_destination.parent.mkdir(parents=True, exist_ok=True)
    raw_destination.write_bytes(image)
    manifest = dict(metadata, runtime=RUNTIME_VERSION, model=name,
                    namespace="/data/npu/", mode=args.mode.upper(), split=False,
                    storage="raw-slot", file_params_ptr=None,
                    slot_offset=args.slot_offset,
                    mapped_address=OSPI_MMAP_BASE + args.slot_offset,
                    raw_offset=0, payload_offset=0,
                    slot_bytes=OSPI_MODEL_BYTES,
                    raw_image=str(raw_destination))
    (args.output_root / (name + ".manifest.json")).write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    args.manifest_header.parent.mkdir(parents=True, exist_ok=True)
    args.manifest_header.write_text(manifest_header(metadata, name),
                                    encoding="utf-8")
    if args.c_array:
        args.c_array.parent.mkdir(parents=True, exist_ok=True)
        args.c_array.write_text(c_array(image, args.symbol), encoding="utf-8")
    exec_bytes = metadata["exec_ram_" + args.mode]
    print(f"{args.input} -> raw image {raw_destination} "
          f"({args.mode.upper()}, working RAM {exec_bytes} B, "
          f"external RAM {metadata['ext_ram_bytes']} B)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
