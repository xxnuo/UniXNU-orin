# UniXNU-orin

UniXNU format-2 device repository for **NVIDIA Jetson AGX Orin 64GB** (`p3737-0000+p3701-0005`, `tegra234`) running `macos-27.3-26C5035r` (`arm64e`).

## Phase 2 / 3 Configuration

- SoC profile: `tegra234` (`../UniXNU-tegra234-common` via `feeds.toml`, patches `0001..0007`).
- OS profile: `macos-27.3-26C5035r` (`kernelcache_sha256 = d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9`).
- Page size: native 16 KiB (`[arch] page_size = 16384`, `CONFIG_XNU_ARM64_16K_PAGES=y`, `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`), enabled after live `ID_AA64MMFR0_EL1 = 0x101125` (`TGran16 = 1`).
- Memory: `/memory@100000000` spans 60 GiB (`0x100000000 + 0xf00000000`) within live `conv-ram` (`0x100000000 + 0xf14e4f000`); `owned_memory_floor = 0x100000000`, `owned_memory_size = 0x400000000` (16 GiB), 64 excluded + 64 outside slots, `memory-outside=0`.
- Storage: `build-orin-nvme-storage.py` delegates `RamBlock` + `VerifiedRoot` to sibling `UniXNU-tegra234-nvme/scripts/build-tegra-nvme-storage.py` (force-loaded `libTegraNvmeStorage.a`, `CONFIG_XNU_NATIVE_UFS=n`, `XNU_TEGRA_NVME_STORAGE=1`, `vmm-present = 1`, `native-ufs-root=1`, `tegra-nvme-smmu-bypass=1`).
- Partitions: `p17` (`unixnu-boot`, `PARTUUID=c4abde0c-893c-4042-9289-3bf619195f8e`), `p18` (`unixnu`, 127.0 GiB LBAs `710434816..976773119`, `PARTUUID=8a68aa56-2ea2-419a-b4be-a6eb77f737d9`).
- Safety: `tegra234` patch `0006` owns PSCI `SYSTEM_RESET` (`0x84000009`) panic/restart fallback; `TegraSourceStorage` owns the single `orin-autoreset=90` timer.
- Identity: `chip_id = "6050"`, `unique_chip_id = a428214f47572b52` (`sha256("1422624327649")[:16]`), `CONFIG_XNU_OWNER_DATA_VOLUME_UUID = "D47A2340-6400-4A78-9E00-0EA710640001"`.
- Kernel args: `-v serial=3 tegra-tcu=1 timebase-hz=24000000 smp=1 memory-outside=0 native-ufs-root=1 tegra-nvme-smmu-bypass=1 orin-autoreset=90 acm_fastsim=1 aks=1 aks-data-identity=2`.

## Verification Commands

From `/home/xxnuo/projects/UniXNU`:

```sh
uv run python unixnu defconfig orin_macos_defconfig -D ../UniXNU-orin --out ../UniXNU-orin/.tmp/out
uv run python unixnu status --json -D ../UniXNU-orin --out ../UniXNU-orin/.tmp/out
uv run python scripts/porting-record.py check --device ../UniXNU-orin
dtc -I dts -O dtb -i ../UniXNU-tegra234-common/dts -o ../UniXNU-orin/.tmp/orin.dtb ../UniXNU-orin/dts/orin.dts
```
