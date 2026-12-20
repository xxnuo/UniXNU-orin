# UniXNU-orin

Device repository for NVIDIA Jetson AGX Orin 64GB Developer Kit (`p3737-0000+p3701-0005`, `tegra234`), targeting `macos-27.3-26C5035r` (`arm64e`, native 16 KiB pages).

## Ownership

- `board.toml`: format-2 board definition (`os_profile = "macos-27.3-26C5035r"`, `loader = "payload"`, `page_size = 16384`, `chip_id = "6050"`, `owned_memory_floor = "0x100000000"`, `owned_memory_size = "0x400000000"`, `vmm-present = 1`, `embedded_components` for `RamBlock`/`VerifiedRoot`).
- `feeds.toml`: pins `tegra234` SoC source (local `../UniXNU-tegra234-common` until published).
- `configs/orin_macos_defconfig`: Phase 2/3 16 KiB + source-storage kernel configuration (`CONFIG_XNU_NATIVE_UFS=n`, `CONFIG_XNU_EXTRA_LD_ARCHIVES` for `libTegraNvmeStorage.a`).
- `dts/orin.dts`: includes `tegra234.dtsi`; 60 GiB `/memory@100000000` inside live `conv-ram`.
- `scripts/build-orin-nvme-storage.py`: delegates storage archive build to sibling `UniXNU-tegra234-nvme`.
- `patches/xnu/series` + `patches/xnu-12377/zzz-boot-progress.patch`: drops only the SM8550 `XNU_SHENG_PMGR` hunk from `zzz-boot-progress.patch`.
- `porting.toml`: structured porting record checked by `scripts/porting-record.py`.

## Boundaries

- Do not touch `/boot/efi/EFI/BOOT/BOOTAA64.efi`, `/boot/extlinux/extlinux.conf`, or `mmcblk0`.
- Keep all macOS storage strictly fenced to GPT partition `unixnu` (`p18`, sectors `710434816..976773119`, `PARTUUID=8a68aa56-2ea2-419a-b4be-a6eb77f737d9`).
- See `../UniXNU/docs/porting/device-repository.md`, `../UniXNU/docs/porting/macos.md`, and `../UniXNU/reports/jetson-agx-orin-64g-porting.md`.
