# UniXNU-orin

UniXNU format-2 device repository for **NVIDIA Jetson AGX Orin 64GB** (`p3737-0000+p3701-0005`, `tegra234`) running `macos-27.3-26C5035r` (`arm64e`).

## Configuration Summary

- SoC profile: `tegra234` (`../UniXNU-tegra234-common` via `feeds.toml`).
- OS profile: `macos-27.3-26C5035r` (`kernelcache_sha256 = d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9`).
- Loader: `payload` (EDK2 UEFI -> `UniXNU.efi` -> `Payloads/DarwinBoot.efi`, `BootNext` non-destructive dual-boot).
- Kernel args: `-v serial=3 tegra-tcu=1 vc-text=1 timebase-hz=24000000 smp=1 acm_fastsim=1 aks=1 aks-data-identity=2`.
- Memory handoff: `owned_memory_size = "0x200000000"` (8 GiB), `owned_memory_excluded_ranges = 64`, `owned_memory_outside_ranges = 8`, `loader_inputs = true`.
- Components: `ArmDTPlatform`, `ArmCpu`, `SoftwareAES`, `XnuPrelink`, `DarwinBoot`, `GopFramebuffer`, `AppleKeyStoreState`, `RamBlock`, `VerifiedRoot`.
- Patch series override: `patches/xnu-12377/zzz-boot-progress.patch` drops only the `bsd/kern/bsd_init.c:778` `XNU_SHENG_PMGR` / `sheng_pmgr_run()` hunk (which fails to apply on `ac9718fb...`); all other 80 `os:` patches are referenced unchanged.

## Verification Commands

From `/home/xxnuo/projects/UniXNU`:

```sh
uv run python unixnu defconfig orin_macos_defconfig -D ../UniXNU-orin --out ../UniXNU-orin/.tmp/out
uv run python unixnu status -D ../UniXNU-orin --out ../UniXNU-orin/.tmp/out
uv run python scripts/porting-record.py check --device ../UniXNU-orin
dtc -I dts -O dtb -i ../UniXNU-tegra234-common/dts -o ../UniXNU-orin/.tmp/orin.dtb ../UniXNU-orin/dts/orin.dts
```

## Parameterized Fields Pending Live Hardware Telemetry (`orin-hw`)

- `dts/orin.dts`: `memory@100000000` currently uses the verified `0x100000000..0x83308bfff` contiguous RAM window (`0x73308c000` bytes). Finalize `owned_memory_floor` / `owned_memory_outside_reserved` and carveouts (`linux,cma`, `framebuffer@10,35e00000`, `vpr-carveout`) from live UEFI `GetMemoryMap()` `conv-ram` telemetry.
- `board.toml` `[userdata]`: `p18` LBAs match the planned `710434816..976773119` (127.0 GiB, 512B sectors); fill exact `PARTUUID`s (`p17`/`p18`) and `BootXXXX` once recorded by `orin-hw`.
- `configs/orin_macos_defconfig`: defaults to 4 KiB pages (`CONFIG_XNU_ARM64_16K_PAGES=n`); re-evaluate only if live `ID_AA64MMFR0_EL1.TGran16` reports support.
- `feeds.toml`: switch `tegra234` from `local = "../UniXNU-tegra234-common"` to `git` + 40-char `commit` once published.
- `board.toml` `[payload.adt]`: `chip_id = "6050"`, `unique_chip_id = "required"` (supply via `--unique-chip-id` / `UNIXNU_UNIQUE_CHIP_ID`).
- Phase 4 software Metal (`XnuCpuMetal.bundle`) and bare-metal NVMe (`UniXNU-tegra234-nvme`) integration are tracked separately.
