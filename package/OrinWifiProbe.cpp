// SPDX-License-Identifier: BSD-2-Clause-Patent
// Phase 1 strictly read-only PCIe C5 + SMMU-500 (smmu_niso0 SID 0x14) +
// Realtek RTL8852BE (10ec:b852) hardware probe for Jetson AGX Orin 64G
// (macos-27.3-26C5035r).
//
// Default-on (0 extra boot-arg bytes; pass wifi=0 to skip). Performs zero MMIO
// writes to SMMU, PCIe C5, or RTL8852BE BAR2, and checks BPMP power domain 5
// (PCIEX8A) + clock 225 (PEX1_C5_CORE) before touching any PCIe C5 register so
// EL3 RAS aborts are impossible even if UEFI tore down PCIe C5.
#include "OrinWifiRtw89.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#include "TegraBpmp.h"

#define WIFI_LOG(fmt, ...)            \
  do {                                \
    kprintf(fmt, ##__VA_ARGS__);      \
    IOLog(fmt, ##__VA_ARGS__);        \
  } while (0)

extern "C" volatile int32_t orin_wifi_stage = 0;
extern "C" volatile uint32_t orin_wifi_smmu_action = 0xffU;
extern "C" volatile uint32_t orin_wifi_vid_did = 0U;
extern "C" volatile uint64_t orin_wifi_bar2_phys = 0ULL;
extern "C" volatile uint32_t orin_wifi_sys_cfg1 = 0U;
extern "C" volatile uint32_t orin_wifi_chip_cut = 0xffU;
extern "C" volatile uint32_t orin_wifi_efuse_autoload = 0U;
extern "C" void orin_wifi_rtw89_driver_start(void) __attribute__((weak_import));

namespace {

using namespace orin_wifi_rtw89;

volatile int gProbeStarted = 0;

struct MmioCtx {
  volatile uint8_t *base;
  size_t bytes;
};

int smmuRead32(void *cookie, size_t off, uint32_t *out) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  if (!ctx || !ctx->base || !out || off > ctx->bytes - 4U || (off & 3U)) return -1;
  *out = *reinterpret_cast<volatile uint32_t *>(ctx->base + off);
  return 0;
}

uint8_t barRead8(void *cookie, uint32_t off) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  return *reinterpret_cast<volatile uint8_t *>(ctx->base + off);
}

uint16_t barRead16(void *cookie, uint32_t off) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  return *reinterpret_cast<volatile uint16_t *>(ctx->base + off);
}

uint32_t barRead32(void *cookie, uint32_t off) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  return *reinterpret_cast<volatile uint32_t *>(ctx->base + off);
}

void wifiDelayUs(void *, uint32_t us) {
  IODelay(us);
}

IOMemoryMap *mapMmio(uint64_t phys, size_t size) {
  IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
  if (!mem) return nullptr;
  IOMemoryMap *map = mem->map(kIOMapInhibitCache);
  mem->release();
  if (!map || !map->getVirtualAddress() || map->getLength() < size) {
    OSSafeReleaseNULL(map);
    return nullptr;
  }
  return map;
}

bool checkPcieC5PowerAndClock(uint32_t *outPd, int64_t *outRate) {
  IOMemoryMap *hspMap = mapMmio(TEGRA234_HSP_TOP0_PHYS, TEGRA234_HSP_TOP0_SIZE);
  IOMemoryMap *txMap = mapMmio(TEGRA234_BPMP_SHMEM_TX_PHYS, TEGRA234_BPMP_SHMEM_TX_SIZE);
  IOMemoryMap *rxMap = mapMmio(TEGRA234_BPMP_SHMEM_RX_PHYS, TEGRA234_BPMP_SHMEM_RX_SIZE);
  uint32_t pdState = 0xffU;
  int64_t rate = -1;
  bool ok = false;

  if (hspMap && txMap && rxMap) {
    tegra_bpmp_t bpmp = {};
    auto *hsp = reinterpret_cast<volatile uint8_t *>(hspMap->getVirtualAddress());
    auto *tx = reinterpret_cast<volatile uint8_t *>(txMap->getVirtualAddress());
    auto *rx = reinterpret_cast<volatile uint8_t *>(rxMap->getVirtualAddress());
    if (tegra_bpmp_init(&bpmp, hsp, TEGRA234_HSP_TOP0_SIZE, tx, rx, wifiDelayUs, nullptr) == 0) {
      if (*reinterpret_cast<volatile uint32_t *>(bpmp.tx_queue + 4U) == TEGRA_IVC_STATE_ESTABLISHED) {
        bpmp.synced = 1U;
      }
      uint32_t reply = 0U;
      if (tegra_bpmp_ping(&bpmp, 0x00574946U, &reply) == 0 ||
          (tegra_bpmp_channel_sync(&bpmp, 500000U) == 0 &&
           tegra_bpmp_ping(&bpmp, 0x00574946U, &reply) == 0)) {
        const int rcPd = tegra_bpmp_pg_get_state(&bpmp, kPcieC5PowerDomainId, &pdState);
        const int rcClk = tegra_bpmp_clk_get_rate(&bpmp, kPcieC5CoreClockId, &rate);
        ok = (rcPd == 0 && rcClk == 0 && pdState == BPMP_PG_STATE_ON && rate > 0);
      }
    }
  }
  OSSafeReleaseNULL(rxMap);
  OSSafeReleaseNULL(txMap);
  OSSafeReleaseNULL(hspMap);

  if (outPd) *outPd = pdState;
  if (outRate) *outRate = rate;
  return ok;
}

bool probeConfigReadOnly(uint64_t base, size_t size, uint32_t *outVidDid,
                         uint32_t *outSubsys, uint8_t *outRev, uint16_t *outCmd,
                         uint64_t *outRawBar2, uint64_t *outCpuBar2) {
  if (outVidDid) *outVidDid = 0xffffffffU;
  IOMemoryMap *cfgMap = mapMmio(base, size);
  if (!cfgMap) return false;
  volatile uint8_t *cfg = reinterpret_cast<volatile uint8_t *>(cfgMap->getVirtualAddress());
  const uint32_t vidDid = *reinterpret_cast<volatile uint32_t *>(cfg + kPciRegVendorDevice);
  if (outVidDid) *outVidDid = vidDid;
  if (!isRtl8852beVidDid(vidDid)) {
    cfgMap->release();
    return false;
  }
  const uint16_t cmd = *reinterpret_cast<volatile uint16_t *>(cfg + kPciRegCommand);
  const uint8_t rev = static_cast<uint8_t>(*reinterpret_cast<volatile uint32_t *>(cfg + kPciRegRevClass) & 0xffU);
  const uint64_t bar2Lo = *reinterpret_cast<volatile uint32_t *>(cfg + kPciRegBar2Low);
  const uint64_t bar2Hi = *reinterpret_cast<volatile uint32_t *>(cfg + kPciRegBar2High);
  const uint32_t subsys = *reinterpret_cast<volatile uint32_t *>(cfg + kPciRegSubsys);
  cfgMap->release();

  const uint64_t rawBar2 = (bar2Hi << 32) | bar2Lo;
  const uint64_t cpuBar2 = translatePcieC5Bar2(rawBar2);
  if (outSubsys) *outSubsys = subsys;
  if (outRev) *outRev = rev;
  if (outCmd) *outCmd = cmd;
  if (outRawBar2) *outRawBar2 = rawBar2;
  if (outCpuBar2) *outCpuBar2 = cpuBar2;
  return true;
}

void runWifiProbe() {
  uint32_t wifiArg = 1U;
  if (PE_parse_boot_argn("wifi", &wifiArg, sizeof(wifiArg)) && wifiArg == 0U) {
    orin_wifi_stage = -1;
    WIFI_LOG("OrinWifiRtw89: skipped (wifi=0)\n");
    return;
  }

  // 1. BPMP power/clock guard before any PCIe C5 MMIO (prevents EL3 RAS abort).
  uint32_t pdState = 0xffU;
  int64_t clkRate = -1;
  if (!checkPcieC5PowerAndClock(&pdState, &clkRate)) {
    orin_wifi_stage = -2;
    WIFI_LOG("OrinWifiRtw89: PCIe C5 power/clk OFF (pd=%u clk=%lld), skipping MMIO\n",
             pdState, static_cast<long long>(clkRate));
    return;
  }
  orin_wifi_stage = 1;
  WIFI_LOG("OrinWifiRtw89: BPMP PCIe C5 ready pd=%u clk=%lldHz\n",
           pdState, static_cast<long long>(clkRate));

  // 2. Read-only SMMU-500 smmu_niso0 (0x12000000) SID 0x14 inspection.
  if (IOMemoryMap *smmuMap = mapMmio(kSmmuNiso0Base, kSmmuMapBytes)) {
    MmioCtx smmuCtx = {reinterpret_cast<volatile uint8_t *>(smmuMap->getVirtualAddress()),
                       smmuMap->getLength()};
    SmmuIo smmuIo = {&smmuCtx, smmuCtx.bytes, smmuRead32, nullptr, nullptr};
    const SmmuStreamReport rep = inspectSmmuStream(smmuIo, kPcieC5StreamId);
    orin_wifi_smmu_action = static_cast<uint32_t>(rep.action);
    WIFI_LOG("OrinWifiRtw89: SMMU 0x%llx sid=0x%x action=%u IDR0=0x%x sCR0=0x%x GFSR=0x%x slot=%u\n",
             kSmmuNiso0Base, kPcieC5StreamId, static_cast<unsigned>(rep.action),
             rep.idr0, rep.scr0, rep.gfsr, rep.matchedSlot);
    smmuMap->release();
  } else {
    WIFI_LOG("OrinWifiRtw89: failed to map SMMU 0x%llx\n", kSmmuNiso0Base);
  }
  orin_wifi_stage = 2;

  // 3. PCIe C5 APPL (0x141a0000) PERST# & LTSSM check.
  IOMemoryMap *applMap = mapMmio(kPcieC5ApplBase, kPcieC5ApplSize);
  if (!applMap) {
    orin_wifi_stage = -3;
    WIFI_LOG("OrinWifiRtw89: failed to map PCIe C5 APPL 0x%llx\n", kPcieC5ApplBase);
    return;
  }
  volatile uint8_t *appl = reinterpret_cast<volatile uint8_t *>(applMap->getVirtualAddress());
  const uint32_t pinmux = *reinterpret_cast<volatile uint32_t *>(appl + kPcieApplPinmux);
  const uint32_t ctrl = *reinterpret_cast<volatile uint32_t *>(appl + kPcieApplCtrl);
  const uint32_t dbg = *reinterpret_cast<volatile uint32_t *>(appl + kPcieApplDebug);
  applMap->release();
  WIFI_LOG("OrinWifiRtw89: APPL PINMUX=0x%x CTRL=0x%x DEBUG=0x%x\n", pinmux, ctrl, dbg);
  if (!pcieC5ApplReady(pinmux, ctrl)) {
    orin_wifi_stage = -4;
    WIFI_LOG("OrinWifiRtw89: PCIe C5 APPL not ready\n");
    return;
  }
  orin_wifi_stage = 3;

  // 4. PCIe C5 DBI (0x3a080000) Root Port read-only check.
  IOMemoryMap *dbiMap = mapMmio(kPcieC5DbiBase, kPcieC5DbiSize);
  if (!dbiMap) {
    orin_wifi_stage = -5;
    WIFI_LOG("OrinWifiRtw89: failed to map PCIe C5 DBI 0x%llx\n", kPcieC5DbiBase);
    return;
  }
  volatile uint8_t *dbi = reinterpret_cast<volatile uint8_t *>(dbiMap->getVirtualAddress());
  const uint32_t rpVidDid = *reinterpret_cast<volatile uint32_t *>(dbi + kPciRegVendorDevice);
  const uint16_t rpCmd = *reinterpret_cast<volatile uint16_t *>(dbi + kPciRegCommand);
  const uint16_t rpLnkSta = *reinterpret_cast<volatile uint16_t *>(dbi + kPciRegPcieCap + kPciPcieLnkStaOff);
  dbiMap->release();
  const PcieLinkStatus link = decodePcieLinkStatus(rpLnkSta);
  WIFI_LOG("OrinWifiRtw89: DBI VID:DID=0x%08x CMD=0x%04x link=Gen%u x%u dl=%u\n",
           rpVidDid, rpCmd, link.speedGen, link.width, link.dlActive ? 1U : 0U);
  if (isDeadMmio32(rpVidDid) || rpVidDid == 0U) {
    orin_wifi_stage = -6;
    return;
  }
  orin_wifi_stage = 4;

  // 5. Endpoint config space via ECAM Bus 1 (0x2b30100000), fallback CFG0 (0x3a000000).
  uint32_t epVidDid = 0xffffffffU;
  uint32_t epSubsys = 0U;
  uint8_t epRev = 0U;
  uint16_t epCmd = 0U;
  uint64_t rawBar2 = 0ULL;
  uint64_t cpuBar2 = 0ULL;
  const char *cfgSource = "ECAM";
  bool cfgOk = probeConfigReadOnly(kPcieC5EcamBus1Base, kPcieC5EcamBus1Size,
                                   &epVidDid, &epSubsys, &epRev, &epCmd, &rawBar2, &cpuBar2);
  if (!cfgOk) {
    cfgSource = "CFG0";
    cfgOk = probeConfigReadOnly(kPcieC5CfgBase, kPcieC5CfgSize,
                                &epVidDid, &epSubsys, &epRev, &epCmd, &rawBar2, &cpuBar2);
  }
  if (!cfgOk) {
    orin_wifi_stage = -7;
    WIFI_LOG("OrinWifiRtw89: endpoint not found via ECAM/CFG0 (last vid_did=0x%08x)\n", epVidDid);
    return;
  }
  orin_wifi_vid_did = epVidDid;
  if (cpuBar2 == 0ULL) {
    cpuBar2 = kRtl8852beBar2Default;
  }
  orin_wifi_bar2_phys = cpuBar2;
  WIFI_LOG("OrinWifiRtw89: EP via %s VID:DID=0x%08x subsys=0x%08x rev=0x%02x CMD=0x%04x rawBAR2=0x%llx cpuBAR2=0x%llx\n",
           cfgSource, epVidDid, epSubsys, epRev, epCmd, rawBar2, cpuBar2);
  if ((epCmd & kPciCmdMemSpace) == 0U) {
    orin_wifi_stage = -8;
    WIFI_LOG("OrinWifiRtw89: EP MEM space disabled (CMD=0x%04x), skipping BAR2 MMIO\n", epCmd);
    return;
  }
  orin_wifi_stage = 5;

  // 6. Strictly read-only BAR2 (1 MiB) probe of RTL8852BE AON/SYSON/PCIe registers.
  IOMemoryMap *bar2Map = mapMmio(cpuBar2, kRtl8852beBar2Size);
  if (!bar2Map) {
    orin_wifi_stage = -9;
    WIFI_LOG("OrinWifiRtw89: failed to map BAR2 0x%llx\n", cpuBar2);
    return;
  }
  MmioCtx bar2Ctx = {reinterpret_cast<volatile uint8_t *>(bar2Map->getVirtualAddress()),
                     bar2Map->getLength()};
  RegIo regIo = {&bar2Ctx, barRead8, barRead16, barRead32,
                 nullptr, nullptr, nullptr, nullptr, wifiDelayUs};
  ProbeSnapshot snap = {};
  const Status st = readProbeSnapshot(regIo, &snap);
  bar2Map->release();
  if (st != Status::Ok) {
    orin_wifi_stage = -10;
    WIFI_LOG("OrinWifiRtw89: BAR2 read failed st=%u SYS_CFG1=0x%08x\n",
             static_cast<unsigned>(st), snap.sysCfg1);
    return;
  }
  orin_wifi_sys_cfg1 = snap.sysCfg1;
  orin_wifi_chip_cut = snap.chipCut;
  orin_wifi_efuse_autoload = snap.efuseAutoloadOk ? 1U : 0U;
  orin_wifi_stage = 6;
  WIFI_LOG("OrinWifiRtw89: Phase1 OK RTL8852BE cut=C%cV(%u) hci=%u autoload=%u "
           "SYSCFG1=0x%08x SYSSTS1=0x%08x ISO=0x%04x FEN=0x%04x "
           "PCIE_INIT=0x%08x HIMR00=0x%08x HISR00=0x%08x LBC=0x%08x\n",
           chipCutLetter(snap.chipCut), snap.chipCut, snap.hciSel,
           snap.efuseAutoloadOk ? 1U : 0U, snap.sysCfg1, snap.sysStatus1,
           snap.sysIsoCtrl, snap.sysFuncEn, snap.pcieInitCfg1,
           snap.pcieHimr00, snap.pcieHisr00, snap.lbcWatchdog);
  if (wifiArg >= 2U && &orin_wifi_rtw89_driver_start) {
    WIFI_LOG("OrinWifiRtw89: wifi=%u -> launching Phase 2 Rtw89Wifi driver\n", wifiArg);
    orin_wifi_rtw89_driver_start();
  }
}

void wifiProbeWorker(void *, wait_result_t) {
  runWifiProbe();
  thread_terminate(current_thread());
}

} // namespace

extern "C" void orin_wifi_probe(void) {
  if (__atomic_exchange_n(&gProbeStarted, 1, __ATOMIC_ACQ_REL) != 0) return;
  thread_t th = nullptr;
  if (kernel_thread_start(wifiProbeWorker, nullptr, &th) == KERN_SUCCESS) {
    thread_deallocate(th);
  } else {
    orin_wifi_stage = -99;
    WIFI_LOG("OrinWifiRtw89: failed to start probe worker\n");
  }
}
