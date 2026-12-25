# UniXNU-orin

UniXNU format-2 device repository for **NVIDIA Jetson AGX Orin 64GB** (`p3737-0000+p3701-0005`, `tegra234`) running `macos-27.3-26C5035r` (`arm64e`).

## Current Configuration

- SoC profile: `tegra234` (`../UniXNU-tegra234-common` via `feeds.toml`).
- OS profile: `macos-27.3-26C5035r` (`kernelcache_sha256 = d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9`), XNU `-O2` + 4 signed-text fixups.
- Page size: native 16 KiB (`[arch] page_size = 16384`, `CONFIG_XNU_ARM64_16K_PAGES=y`, `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n`).
- Memory: `/memory@100000000` spans 60 GiB (`0x100000000 + 0xf00000000`); `owned_memory_floor = 0x100000000`, `owned_memory_size = 0x180000000` (6 GiB owned window) + `memory-outside=1` (full 60 GiB UMA adoption with compressor tuning).
- GPU & Video: bare-metal GA10B (`SM87`, `1300.5 MHz`, 48 GiB UMA, GFXP preemption, TSG interleave priority, hardware PMU utilization) via `../UniXNU-nvidia-gpu`, `NativeMetal` (`jetson` branch, AIR -> NIR -> NAK SM87 + HMMA Tensor Core + cross-pass GR batching + in-band direct framebuffer fetch + GPU CE blocklinear mip packing + zero-alloc inline `PushBuf`), and Tegra234 Host1x/NVDEC/NVENC (`orin-video=1`) via `../UniXNU-tegra234-video`.
- Display: 1920x1080@60Hz zero-copy `NVC67E` `win0` hardware page flip (`orin-disp-flip=1`, `orin-disp-smmu=1`, `gop-latch-2stage=0`) over `smmu_iso` 4-level 48-bit S1 (`MC_SID` `0x7f -> 0x1`), hardware `LOADV` completion notifier, 50 ns direct MMIO `NVC67E_GET_LINE` VBlank (`orin-hw-vblank=5`, 0 DCE HSP IRQs after boot), and 4-5 us GA10B L2 display flush (`nvgpu_flush_l2_for_display`); `orin-hw-cursor=1` remains opt-in.
- Storage: `build-orin-nvme-storage.py` delegates `RamBlock` (`kStagePool=32`) + `VerifiedRoot` to `../UniXNU-tegra234-nvme` (`libTegraNvmeStorage.a`, `native-ufs-root=1`, `tegra-nvme-smmu-bypass=1`, `tegra-data-persist=2`, `tegra-nvme-queues=1`).
- Peripherals: Tegra234 XUSB xHCI HID (`usb=1`), RTL8125B 2.5GbE (`ethernet=1`), RTL8852BE Wi-Fi 6 + BT 5.2 (`wifi=2`), Tegra234 HDA audio (`audio=1 audio-force-pin=1`), MAXN 3-cluster CPU DVFS + PWM3 fan/thermal governor, deterministic FairPlay identity & AKS keybag (`aks=1 aks-sls=3 aks-data-identity=2 aks-keybag=1`).
- Partitions: `p17` (`unixnu-boot`, `PARTUUID=c4abde0c-893c-4042-9289-3bf619195f8e`), `p18` (`unixnu`, 127.0 GiB LBAs `710434816..976773119`, `PARTUUID=8a68aa56-2ea2-419a-b4be-a6eb77f737d9`).
- Identity: `chip_id = "6050"`, `unique_chip_id = a428214f47572b52` (`sha256("1422624327649")[:16]`), `CONFIG_XNU_OWNER_DATA_VOLUME_UUID = "D47A2340-6400-4A78-9E00-0EA710640001"`.

## Verification Commands

From `/home/xxnuo/projects/UniXNU`:

```sh
uv run python unixnu defconfig orin_macos_defconfig -D ../UniXNU-orin --out ../UniXNU-orin/.tmp/out
uv run python unixnu status --json -D ../UniXNU-orin --out ../UniXNU-orin/.tmp/out
uv run python scripts/porting-record.py check --device ../UniXNU-orin
dtc -I dts -O dtb -i ../UniXNU-tegra234-common/dts -o ../UniXNU-orin/.tmp/orin.dtb ../UniXNU-orin/dts/orin.dts
```
