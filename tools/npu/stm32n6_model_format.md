# STM32N6 runtime-loadable models

TikuOS accepts only ST EdgeAI relocatable `network_rel.bin` files on STM32N6.
The old TN6P envelope, manual EC relocation, and direct epoch-blob submission
are removed. The runtime ABI is the pinned ST EdgeAI 4.0.0 LL-ATON build in
`third_party/st/edgeai/4.0.0/`.

Storage is intentionally separated:

- `drivers/stm32n6/npu/models/` - optional compiler-generated embedded fixtures.
- the reserved OSPI raw slot - one combined model loaded dynamically at runtime.
- `tests/npu/fixtures/` - malformed and fault-injection inputs only.

Generate a combined model with retained debug metadata, for example:

```text
stedgeai generate -m yolov8_256_qdq_int8_od_coco-person.onnx \
  --target stm32n6 -st-neural-art --relocatable ecblob-in-params \
  --memory-pool tools/npu/stm32n6_model.mpool
```

Package the resulting `network_rel.bin` without modifying it:

```text
python tools/npu/stm32n6_relpack.py build/network_rel.bin \
  --output-root data/npu --name network_rel.bin
```

The command emits the unchanged raw image and a JSON/C manifest containing its
exact length and CRC. It checks the model for XIP loading by default; see
"Load mode" below. Provision `network_rel.bin` at OSPI offset `0x00880000`,
or mapped address `0x70880000`, before the scratch region at `0x03ffb000`.
The ST relocatable header is at byte offset zero, and the combined image uses
`file_params_ptr = NULL`. STM32CubeProgrammer can program the raw image
directly when the mapped binary start address and external loader are supplied:

```text
STM32_Programmer_CLI -c port=SWD mode=HOTPLUG \
  -w data/npu/network_rel.bin 0x70880000 -v \
  -el /absolute/path/to/external_loader.stldr -hardRst
```

Direct programming is not power-loss atomic. A partial image is rejected by
the manifest CRC and bounded LL-ATON preflight on the next boot. On-device
callers may use `tiku_n6_model_store_begin()` followed by bounded
`tiku_n6_model_store_step()` calls, but the existing model interlock must be
clear first. Do not use `--c-array`: the combined image is too large for the
255 KiB boot SRAM image.
The compatibility bind spelling remains `/data/npu/network_rel.bin`, but it
resolves directly to the raw OSPI slot rather than a VFS file.

The packager rejects split binaries, requires EdgeAI reloc runtime 8.0 flags,
asynchronous mode, and `LL_ATON_EB_DBG_INFO`. It records the runtime version,
CRC, raw image length, slot offset, mapped address, and combined-image
parameter-pointer policy in the adjacent manifests. The on-device adapter maps
the complete raw image and calls
`ll_aton_reloc_get_info()`, `ll_aton_reloc_install()` and the LL-ATON runtime
lifecycle. No TikuOS layer patches the ST EC/GOT relocations itself.

## Load mode: XIP

The adapter installs models in XIP mode (`TIKU_NPU_LOAD_XIP=1`, the default).
The CPU runs the model's code and reads its read-only data in place, through
the NOR window. Only its data, GOT and `.bss` (including the epoch-controller
blob buffer) are copied into the working RAM, whose size is the header's
`rt_ram_xip` (308,992 B for the COCO model; COPY would need `rt_ram_copy`,
317,400 B). With the PSRAM driver the working RAM goes in the PSRAM NPU slot
at `0x91F00000`, which holds data only and is execute-never; otherwise in the
NPU tier. COPY mode remains available only with the working RAM in SRAM:
`TIKU_NPU_LOAD_XIP=0 TIKU_NPU_EXEC_PSRAM=0` (the build refuses COPY with the
PSRAM slot).

The packager checks for XIP by default (`--mode xip`). It rejects a model with
a relocation into a read-only section, which an XIP install refuses
(`AI_RELOC_RT_ERR_NOT_SUPPORTED`), and a header reporting no working RAM. The
manifest records `mode` and both sizes, `exec_ram_xip` and `exec_ram_copy`.
Package with `--mode copy` for a COPY build.

**The NOR window must stay mapped while a model is installed**, and above all
while it runs: the CPU fetches the model's code from it and the NPU reads the
weights from it. Every indirect OSPI command (read, program, erase, read-id)
takes the window down. The interlock:

- `tiku_npu_run()` takes a window hold (`tiku_ospi_window_hold()`) until the
  submission ends. While it is held the OSPI driver refuses to take the window
  down (`TIKU_OSPI_ERR_BUSY`).
- NVM-region writes are refused, writing nothing: `tiku_tier_nvm_write()`
  returns `TIKU_MEM_ERR_BUSY`. Callers may retry after the inference.
- The `.persistent` mirror flush, run at every NVM window close, is deferred
  and reports success. It runs when the hold is dropped, so a power cut during
  that one inference loses the update.
- `xflash` refuses every subcommand. After running one, it maps the window
  again.
- Model-store writes are refused while a model is bound, as before.
- Outside a run, the adapter maps the window before every call into the model
  (load, deinit, I/O-buffer queries, submit), because a writer may have left
  it down.

## Memory pools

RESET activation pools must remain inside the linker-owned NPU tier;
non-relocatable COPY pools (LL-ATON pool type 2, unrelated to the load mode)
must target writable runtime RAM, not the mapped NOR model source. The
packager rejects absolute COPY pools targeting the OSPI window; regenerate
those models with the relocatable parameter pool. IO metadata is obtained from
LL-ATON debug descriptors after installation; models must not be generated
with `--no-dbg-info`.
