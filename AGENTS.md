# UniXNU-orin

Device repository for NVIDIA Jetson AGX Orin 64GB Developer Kit (`p3737-0000+p3701-0005`, `tegra234`), targeting `macos-27.3-26C5035r` (`arm64e`).

## Ownership

- `board.toml`: format-2 board definition (`os_profile = "macos-27.3-26C5035r"`, `loader = "payload"`, `chip_id = "6050"`, `owned_memory_size = "0x200000000"`, `owned_memory_excluded_ranges = 64`).
- `feeds.toml`: pins `tegra234` SoC source (local `../UniXNU-tegra234-common` until published).
- `configs/orin_macos_defconfig`: board kernel configuration.
- `dts/orin.dts`: includes `tegra234.dtsi`; supplies `/model`, `/compatible`, contiguous `/memory`, and documented carveout notes pending live UEFI `GetMemoryMap()` telemetry.
- `patches/xnu/series` + `patches/xnu-12377/zzz-boot-progress.patch`: overrides the OS series solely to drop the SM8550-specific `XNU_SHENG_PMGR` hunk from `zzz-boot-progress.patch` (preserving all remaining 80 OS patches verbatim).
- `porting.toml`: structured format-1 porting record.

## Boundaries

- Do not touch `/boot/efi/EFI/BOOT/BOOTAA64.efi`, `/boot/extlinux/extlinux.conf`, or `mmcblk0`.
- Keep all macOS storage strictly fenced to GPT partition `unixnu` (`p18`, sectors `710434816..976773119`, 512B logical blocks).
- See `../UniXNU/docs/porting/device-repository.md`, `../UniXNU/docs/porting/macos.md`, and `../UniXNU/reports/jetson-agx-orin-64g-porting.md`.
