// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Host-testable Jetson AGX Orin 64G PCIe C5 (pcie@141a0000, 0005:01:00.0),
// Tegra234 SMMU-500 smmu_niso0 (0x12000000, SID 0x14), and Realtek RTL8852BE
// (10ec:b852 / 10ec:b85b) hardware definitions and Phase 1 read-only probe core.
//
// Hardware facts verified against live Jetson AGX Orin 64G DT/lspci/iomem and
// Linux nv-tegra drivers/net/wireless/realtek/rtw89/{rtw8852b,rtw8852be,efuse,pci,reg}.{c,h}.
//
// No STL, exceptions, or RTTI so this header compiles identically under XNU
// kernel clang (-mgeneral-regs-only) and host clang++/g++ -std=c++17 -Werror.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace orin_wifi_rtw89 {

// Verified Jetson AGX Orin 64G PCIe C5 hardware facts (pcie@141a0000 / 0005:01:00.0).
static constexpr uint64_t kPcieC5ApplBase = 0x141a0000ULL;
static constexpr uint64_t kPcieC5ApplSize = 0x1000ULL;
static constexpr uint32_t kPcieApplPinmux = 0x0000U;
static constexpr uint32_t kPcieApplCtrl = 0x0004U;
static constexpr uint32_t kPcieApplDebug = 0x00d0U;
static constexpr uint32_t kPcieApplPinmuxPexRst = 1U << 0; // 1 = PERST# deasserted
static constexpr uint32_t kPcieApplCtrlLtssmEn = 1U << 7;  // 1 = LTSSM enabled

static constexpr uint64_t kPcieC5CfgBase = 0x3a000000ULL;
static constexpr uint64_t kPcieC5CfgSize = 0x1000ULL;
static constexpr uint64_t kPcieC5AtuDmaBase = 0x3a040000ULL;
static constexpr uint64_t kPcieC5DbiBase = 0x3a080000ULL;
static constexpr uint64_t kPcieC5DbiSize = 0x1000ULL;
static constexpr uint64_t kPcieC5EcamBase = 0x2b30000000ULL;
static constexpr uint64_t kPcieC5EcamBus1Base = 0x2b30100000ULL;
static constexpr uint64_t kPcieC5EcamBus1Size = 0x1000ULL;

// DT non-prefetchable 32-bit MEM range: PCI 0x40000000..0x47ffffff -> CPU 0x2b28000000..0x2b2fffffff.
static constexpr uint64_t kPcieC5Mem32PciBase = 0x40000000ULL;
static constexpr uint64_t kPcieC5Mem32CpuBase = 0x2b28000000ULL;
static constexpr uint64_t kPcieC5Mem32Span = 0x08000000ULL;
// DT prefetchable 64-bit MEM range: 1:1 CPU/PCI 0x2800000000..0x2b27ffffff.
static constexpr uint64_t kPcieC5PrefCpuBase = 0x2800000000ULL;
static constexpr uint64_t kPcieC5PrefSpan = 0x328000000ULL;

// BPMP power domain and core clock (verified from live DT pcie@141a0000).
static constexpr uint32_t kPcieC5PowerDomainId = 5U;   // TEGRA234_POWER_DOMAIN_PCIEX8A
static constexpr uint32_t kPcieC5CoreClockId = 225U;   // TEGRA234_CLK_PEX1_C5_CORE (0xe1)
static constexpr uint32_t kPcieC5ResetApbId = 130U;    // 0x82
static constexpr uint32_t kPcieC5ResetCoreId = 129U;   // 0x81
static constexpr uint32_t kPcieC5IntrSpi = 53U;        // GICv3 IRQ 85 (0x35)
static constexpr uint32_t kPcieC5MsiSpi = 54U;         // GICv3 IRQ 86 (0x36)

// PCI configuration space offsets.
static constexpr uint32_t kPciRegVendorDevice = 0x00U;
static constexpr uint32_t kPciRegCommand = 0x04U;
static constexpr uint32_t kPciRegRevClass = 0x08U;
static constexpr uint32_t kPciRegBar2Low = 0x18U;
static constexpr uint32_t kPciRegBar2High = 0x1cU;
static constexpr uint32_t kPciRegSubsys = 0x2cU;
static constexpr uint32_t kPciRegPmCsr = 0x44U;
static constexpr uint32_t kPciRegMsiCtrl = 0x50U;
static constexpr uint32_t kPciRegPcieCap = 0x70U;
static constexpr uint32_t kPciPcieLnkCtlOff = 0x10U;
static constexpr uint32_t kPciPcieLnkStaOff = 0x12U;

static constexpr uint16_t kPciCmdMemSpace = 1U << 1;
static constexpr uint16_t kPciCmdBusMaster = 1U << 2;
static constexpr uint16_t kPciCmdIntxDisable = 1U << 10;

static constexpr uint16_t kPciVendorNvidia = 0x10deU;
static constexpr uint16_t kPciDeviceOrinC5Rp = 0x229aU;
static constexpr uint32_t kPciVidDidOrinC5Rp =
    (uint32_t(kPciDeviceOrinC5Rp) << 16) | uint32_t(kPciVendorNvidia);

static constexpr uint16_t kPciVendorRealtek = 0x10ecU;
static constexpr uint16_t kPciDeviceRtl8852be = 0xb852U;
static constexpr uint16_t kPciDeviceRtl8852beAlt = 0xb85bU;
static constexpr uint32_t kPciVidDidRtl8852be =
    (uint32_t(kPciDeviceRtl8852be) << 16) | uint32_t(kPciVendorRealtek);
static constexpr uint32_t kPciVidDidRtl8852beAlt =
    (uint32_t(kPciDeviceRtl8852beAlt) << 16) | uint32_t(kPciVendorRealtek);

static constexpr uint64_t kRtl8852beBar2Default = 0x2b28000000ULL;
static constexpr uint64_t kRtl8852beBar2Size = 0x100000ULL; // 1 MiB

// SMMU-500 smmu_niso0 owning PCIe C5 (pcie@141a0000, TEGRA234_SID_PCIE5 = 0x14).
// Shared with PCIe C4 NVMe (SID 0x13) and HDA (SID 0x03).
static constexpr uint64_t kSmmuNiso0Base = 0x12000000ULL;
static constexpr uint64_t kSmmuMapBytes = 0x10000ULL;
static constexpr uint16_t kPcieC5StreamId = 0x14U;

enum SmmuReg : size_t {
  kSmmuScr0 = 0x0000U,
  kSmmuIdr0 = 0x0020U,
  kSmmuGfsr = 0x0048U,
  kSmmuSmrBase = 0x0800U,
  kSmmuS2crBase = 0x0c00U,
};

static constexpr uint32_t kSmmuScr0ClientPd = 1U << 0;
static constexpr uint32_t kSmmuScr0ExidEnable = 1U << 3;
static constexpr uint32_t kSmmuScr0Usfcfg = 1U << 10;
static constexpr uint32_t kSmmuIdr0Exids = 1U << 8;
static constexpr uint32_t kSmmuIdr0Sms = 1U << 27;
static constexpr uint32_t kSmmuSmrValid = 1U << 31;
static constexpr uint32_t kSmmuS2crExidValid = 1U << 10;
static constexpr uint32_t kSmmuS2crTypeMask = 3U << 16;
static constexpr uint32_t kSmmuS2crTypeTrans = 0U << 16;
static constexpr uint32_t kSmmuS2crTypeBypass = 1U << 16;

// RTL8852BE AX-generation BAR2 registers (verified against Linux rtw89/reg.h & pci.h).
enum Rtw89Reg : uint32_t {
  kRegSysIsoCtrl = 0x0000U,       // R_AX_SYS_ISO_CTRL (16-bit)
  kRegSysFuncEn = 0x0002U,        // R_AX_SYS_FUNC_EN (16-bit)
  kRegSysWlEfuseCtrl = 0x000aU,   // R_AX_SYS_WL_EFUSE_CTRL (16-bit)
  kRegEfuseCtrl = 0x0030U,        // R_AX_EFUSE_CTRL (32-bit)
  kRegEfuseCtrl1V1 = 0x0038U,     // R_AX_EFUSE_CTRL_1_V1 (32-bit)
  kRegPmcDbgCtrl2 = 0x00ccU,      // R_AX_PMC_DBG_CTRL2 (8-bit)
  kRegSysCfg1 = 0x00f0U,          // R_AX_SYS_CFG1 (32-bit)
  kRegSysStatus1 = 0x00f4U,       // R_AX_SYS_STATUS1 (32-bit)
  kRegPcieInitCfg1 = 0x1000U,     // R_AX_PCIE_INIT_CFG1 (32-bit)
  kRegPcieHimr00 = 0x10b0U,       // R_AX_PCIE_HIMR00 (32-bit)
  kRegPcieHisr00 = 0x10b4U,       // R_AX_PCIE_HISR00 (32-bit)
  kRegLbcWatchdog = 0x11d8U,      // R_AX_LBC_WATCHDOG (32-bit)
};

// Bitfields for RTL8852BE AON/SYSON/EFUSE registers.
static constexpr uint16_t kSysIsoEb2Core = 1U << 8;        // B_AX_ISO_EB2CORE
static constexpr uint16_t kSysIsoPwcEv2EfB14 = 1U << 14;   // B_AX_PWC_EV2EF_B14
static constexpr uint16_t kSysIsoPwcEv2EfB15 = 1U << 15;   // B_AX_PWC_EV2EF_B15
static constexpr uint16_t kSysWlEfuseAutoloadSus = 1U << 5; // B_AX_AUTOLOAD_SUS
static constexpr uint8_t kPmcDisWrMsk = 1U << 2;           // B_AX_SYSON_DIS_PMCR_AX_WRMSK
static constexpr uint32_t kEfuseCtrlRdy = 1U << 29;        // B_AX_EF_RDY
static constexpr uint32_t kEfuseCtrlAddrShift = 16U;       // B_AX_EF_ADDR_MASK = [26:16]
static constexpr uint32_t kEfuseCtrlAddrMask = 0x07ff0000U;
static constexpr uint32_t kEfuseCtrl1Burst = 1U << 19;     // B_AX_EF_BURST
static constexpr uint32_t kSysCfg1ChipVerShift = 12U;      // B_AX_CHIP_VER_MASK = [15:12]
static constexpr uint32_t kSysCfg1ChipVerMask = 0x0000f000U;
static constexpr uint32_t kSysStatus1AutoWlpon = 1U << 10; // B_AX_AUTO_WLPON
static constexpr uint32_t kSysStatus1HciSelShift = 3U;     // B_AX_PAD_HCI_SEL_V2_MASK = [5:3]
static constexpr uint32_t kSysStatus1HciSelMask = 0x07U;
static constexpr uint32_t kRtw89RegDead = 0xdeadbeefU;

// RTL8852B efuse geometry (verified against rtw8852b_chip_info & struct rtw8852b_efuse).
static constexpr uint32_t kEfuseSecCtrlSize = 4U;
static constexpr uint32_t kEfusePhysicalSize = 1216U;
static constexpr uint32_t kEfuseLogicalSize = 2048U;
static constexpr uint32_t kEfuseXtalKOffset = 0x2b9U;
static constexpr uint32_t kEfuseRfeTypeOffset = 0x2caU;
static constexpr uint32_t kEfuseCountryOffset = 0x2cbU;
static constexpr uint32_t kEfuseMacOffset = 0x400U; // offsetof(rtw8852b_efuse, e.mac_addr)

enum class Status : uint32_t {
  Ok = 0,
  BadArgument,
  InvalidAddress,
  Unsupported,
  Ambiguous,
  Timeout,
  IoError,
  DeadBus,
  CorruptEfuse,
};

inline void dmaFullBarrier() {
#if defined(__aarch64__)
  __asm__ volatile("dsb sy" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

inline bool pcieC5ApplReady(uint32_t pinmux, uint32_t ctrl) {
  return (pinmux & kPcieApplPinmuxPexRst) != 0U &&
         (ctrl & kPcieApplCtrlLtssmEn) != 0U;
}

inline bool isRtl8852beVidDid(uint32_t vidDid) {
  return vidDid == kPciVidDidRtl8852be || vidDid == kPciVidDidRtl8852beAlt;
}

inline bool isValidBar2CpuBase(uint64_t addr) {
  if (addr == 0ULL || addr == UINT64_MAX) return false;
  if ((addr & (kRtl8852beBar2Size - 1ULL)) != 0ULL) return false;
  const bool inMem32 = (addr >= kPcieC5Mem32CpuBase &&
                        addr + kRtl8852beBar2Size <= kPcieC5Mem32CpuBase + kPcieC5Mem32Span);
  const bool inPref = (addr >= kPcieC5PrefCpuBase &&
                       addr + kRtl8852beBar2Size <= kPcieC5PrefCpuBase + kPcieC5PrefSpan);
  return inMem32 || inPref;
}

// Translate raw 64-bit PCI BAR2 address (masked of type bits) to Tegra234 CPU PA.
// Returns 0 if the address lies outside PCIe C5's DT ranges.
inline uint64_t translatePcieC5Bar2(uint64_t rawBar2) {
  const uint64_t addr = rawBar2 & ~0xfULL;
  if (isValidBar2CpuBase(addr)) {
    return addr;
  }
  if (addr >= kPcieC5Mem32PciBase &&
      addr + kRtl8852beBar2Size <= kPcieC5Mem32PciBase + kPcieC5Mem32Span &&
      (addr & (kRtl8852beBar2Size - 1ULL)) == 0ULL) {
    return kPcieC5Mem32CpuBase + (addr - kPcieC5Mem32PciBase);
  }
  return 0ULL;
}

struct PcieLinkStatus {
  uint8_t speedGen;   // 1=2.5GT/s, 2=5GT/s, 3=8GT/s, 4=16GT/s
  uint8_t width;      // negotiated lane width
  bool dlActive;      // Data Link Layer Link Active (bit 13)
};

inline PcieLinkStatus decodePcieLinkStatus(uint16_t lnkSta) {
  PcieLinkStatus out = {};
  out.speedGen = static_cast<uint8_t>(lnkSta & 0x000fU);
  out.width = static_cast<uint8_t>((lnkSta >> 4) & 0x003fU);
  out.dlActive = (lnkSta & (1U << 13)) != 0U;
  return out;
}

inline bool isDeadMmio32(uint32_t val) {
  return val == 0xffffffffU || val == kRtw89RegDead;
}

// Decode RTL8852B chip cut version from R_AX_SYS_CFG1[15:12].
// Returns 0..15 (0=CAV, 1=CBV, 2=CCV, ...) or 0xff on dead bus.
inline uint8_t decodeChipCut(uint32_t sysCfg1) {
  if (isDeadMmio32(sysCfg1)) return 0xffU;
  return static_cast<uint8_t>((sysCfg1 & kSysCfg1ChipVerMask) >> kSysCfg1ChipVerShift);
}

inline char chipCutLetter(uint8_t cv) {
  if (cv < 16U) return static_cast<char>('A' + cv);
  return '?';
}

inline bool isValidMac(const uint8_t mac[6]) {
  if (!mac) return false;
  uint8_t orAll = 0U;
  uint8_t andAll = 0xffU;
  for (unsigned i = 0; i < 6U; ++i) {
    orAll |= mac[i];
    andAll &= mac[i];
  }
  if (orAll == 0U || andAll == 0xffU) return false;
  if ((mac[0] & 0x01U) != 0U) return false; // reject multicast/broadcast
  return true;
}

// Tegra234 SMMU-500 (smmu_niso0 @ 0x12000000) stream inspection and bypass helper.
struct SmmuIo {
  void *cookie;
  size_t registerBytes;
  int (*read32)(void *cookie, size_t offset, uint32_t *out);
  int (*write32)(void *cookie, size_t offset, uint32_t value);
  int (*barrier)(void *cookie);
};

enum class SmmuStreamAction : uint32_t {
  GlobalBypass = 0,
  MatchedBypass,
  UnmatchedBypass,
  NeedsTranslation,
  MatchedFault,
  UnmatchedFault,
  ConflictAmbiguous,
  FaultPending,
  IoError,
  Unsupported,
};

struct SmmuStreamReport {
  SmmuStreamAction action;
  uint32_t idr0;
  uint32_t scr0;
  uint32_t gfsr;
  uint32_t numSmrg;
  uint32_t exids;
  uint32_t matchCount;
  uint32_t matchedSlot;
  uint32_t firstFreeSlot;
  uint32_t contextBank;
  uint32_t smr;
  uint32_t s2cr;
  bool hasFreeSlot;
};

inline bool smmuExidsActive(uint32_t idr0, uint32_t scr0) {
  return (idr0 & kSmmuIdr0Exids) != 0U && (scr0 & kSmmuScr0ExidEnable) != 0U;
}

inline bool smmuSlotValid(uint32_t idr0, uint32_t scr0, uint32_t smr, uint32_t s2cr) {
  return smmuExidsActive(idr0, scr0) ? ((s2cr & kSmmuS2crExidValid) != 0U)
                                     : ((smr & kSmmuSmrValid) != 0U);
}

inline uint32_t smmuSidMask(uint32_t idr0, uint32_t scr0) {
  if (smmuExidsActive(idr0, scr0)) return 0xffffU;
  const uint32_t bits = (idr0 >> 9) & 0xfU;
  return (bits >= 16U) ? 0xffffU : ((1U << bits) - 1U);
}

inline bool smmuSmrMatches(uint32_t idr0, uint32_t scr0, uint32_t smr, uint16_t streamId) {
  const uint32_t sidMask = smmuSidMask(idr0, scr0);
  const uint32_t id = smr & 0xffffU;
  const uint32_t mask = (smr >> 16) & (smmuExidsActive(idr0, scr0) ? 0xffffU : 0x7fffU);
  return ((uint32_t(streamId) ^ id) & ~mask & sidMask) == 0U;
}

inline SmmuStreamReport inspectSmmuStream(const SmmuIo &io, uint16_t streamId) {
  SmmuStreamReport rep = {};
  rep.action = SmmuStreamAction::Unsupported;
  if (!io.read32 || io.registerBytes < kSmmuS2crBase + 4U) return rep;
  if (io.read32(io.cookie, kSmmuIdr0, &rep.idr0) ||
      io.read32(io.cookie, kSmmuScr0, &rep.scr0) ||
      io.read32(io.cookie, kSmmuGfsr, &rep.gfsr)) {
    rep.action = SmmuStreamAction::IoError;
    return rep;
  }
  rep.numSmrg = rep.idr0 & 0xffU;
  rep.exids = smmuExidsActive(rep.idr0, rep.scr0) ? 1U : 0U;
  if (rep.scr0 & kSmmuScr0ClientPd) {
    rep.action = SmmuStreamAction::GlobalBypass;
    return rep;
  }
  if (!(rep.idr0 & kSmmuIdr0Sms) || rep.numSmrg == 0U ||
      kSmmuS2crBase + size_t(rep.numSmrg) * 4U > io.registerBytes) {
    rep.action = SmmuStreamAction::Unsupported;
    return rep;
  }
  if (rep.gfsr != 0U) {
    rep.action = SmmuStreamAction::FaultPending;
    return rep;
  }
  const uint32_t sidMask = smmuSidMask(rep.idr0, rep.scr0);
  if ((uint32_t(streamId) & ~sidMask) != 0U) {
    rep.action = SmmuStreamAction::Unsupported;
    return rep;
  }
  for (uint32_t slot = 0; slot < rep.numSmrg; ++slot) {
    uint32_t smr = 0, s2cr = 0;
    if (io.read32(io.cookie, kSmmuSmrBase + size_t(slot) * 4U, &smr) ||
        io.read32(io.cookie, kSmmuS2crBase + size_t(slot) * 4U, &s2cr)) {
      rep.action = SmmuStreamAction::IoError;
      return rep;
    }
    if (!smmuSlotValid(rep.idr0, rep.scr0, smr, s2cr)) {
      if (!rep.hasFreeSlot) {
        rep.hasFreeSlot = true;
        rep.firstFreeSlot = slot;
      }
      continue;
    }
    if (smmuSmrMatches(rep.idr0, rep.scr0, smr, streamId)) {
      if (rep.matchCount == 0U) {
        rep.matchedSlot = slot;
        rep.smr = smr;
        rep.s2cr = s2cr;
        rep.contextBank = s2cr & 0xffU;
      }
      ++rep.matchCount;
    }
  }
  if (rep.matchCount > 1U) {
    rep.action = SmmuStreamAction::ConflictAmbiguous;
    return rep;
  }
  if (rep.matchCount == 0U) {
    rep.action = (rep.scr0 & kSmmuScr0Usfcfg) ? SmmuStreamAction::UnmatchedFault
                                              : SmmuStreamAction::UnmatchedBypass;
    return rep;
  }
  const uint32_t type = rep.s2cr & kSmmuS2crTypeMask;
  if (type == kSmmuS2crTypeBypass) {
    rep.action = SmmuStreamAction::MatchedBypass;
  } else if (type == kSmmuS2crTypeTrans) {
    rep.action = SmmuStreamAction::NeedsTranslation;
  } else {
    rep.action = SmmuStreamAction::MatchedFault;
  }
  return rep;
}

inline Status configureSmmuStreamBypass(const SmmuIo &io, uint16_t streamId, SmmuStreamReport *out) {
  if (!out || !io.write32 || !io.barrier) return Status::BadArgument;
  *out = inspectSmmuStream(io, streamId);
  if (out->action == SmmuStreamAction::GlobalBypass ||
      out->action == SmmuStreamAction::MatchedBypass ||
      out->action == SmmuStreamAction::UnmatchedBypass) {
    return Status::Ok;
  }
  if (out->action == SmmuStreamAction::ConflictAmbiguous ||
      out->action == SmmuStreamAction::FaultPending ||
      out->action == SmmuStreamAction::IoError ||
      out->action == SmmuStreamAction::Unsupported) {
    return Status::Unsupported;
  }
  if (out->matchCount == 1U) {
    const uint32_t mask = (out->smr >> 16) & (out->exids ? 0xffffU : 0x7fffU);
    if ((mask & smmuSidMask(out->idr0, out->scr0)) != 0U) return Status::Ambiguous;
  }
  const uint32_t slot = (out->matchCount == 1U) ? out->matchedSlot : out->firstFreeSlot;
  if (out->matchCount == 0U && !out->hasFreeSlot) return Status::Unsupported;

  const size_t smrOff = kSmmuSmrBase + size_t(slot) * 4U;
  const size_t s2crOff = kSmmuS2crBase + size_t(slot) * 4U;
  const uint32_t desiredSmr = (out->exids ? 0U : kSmmuSmrValid) | uint32_t(streamId);
  const uint32_t desiredS2cr = kSmmuS2crTypeBypass | (out->exids ? kSmmuS2crExidValid : 0U);

  if (io.write32(io.cookie, s2crOff, kSmmuS2crTypeBypass) || io.barrier(io.cookie)) {
    return Status::IoError;
  }
  if (io.write32(io.cookie, smrOff, desiredSmr) || io.barrier(io.cookie)) {
    return Status::IoError;
  }
  if (out->exids) {
    if (io.write32(io.cookie, s2crOff, desiredS2cr) || io.barrier(io.cookie)) {
      return Status::IoError;
    }
  }
  uint32_t rbSmr = 0, rbS2cr = 0;
  if (io.read32(io.cookie, smrOff, &rbSmr) || io.read32(io.cookie, s2crOff, &rbS2cr)) {
    return Status::IoError;
  }
  if (rbSmr != desiredSmr || rbS2cr != desiredS2cr) return Status::IoError;
  *out = inspectSmmuStream(io, streamId);
  return (out->action == SmmuStreamAction::MatchedBypass) ? Status::Ok : Status::Unsupported;
}

// Register I/O abstraction for host unit testing and kernel BAR2 MMIO.
struct RegIo {
  void *cookie;
  uint8_t (*read8)(void *cookie, uint32_t offset);
  uint16_t (*read16)(void *cookie, uint32_t offset);
  uint32_t (*read32)(void *cookie, uint32_t offset);
  void (*write8)(void *cookie, uint32_t offset, uint8_t value);
  void (*write16)(void *cookie, uint32_t offset, uint16_t value);
  void (*write32)(void *cookie, uint32_t offset, uint32_t value);
  void (*barrier)(void *cookie);
  void (*delayUs)(void *cookie, uint32_t us);
};

// Strictly read-only BAR2 snapshot of RTL8852BE AON/SYSON/PCIe state.
struct ProbeSnapshot {
  uint16_t sysIsoCtrl;
  uint16_t sysFuncEn;
  uint16_t sysWlEfuseCtrl;
  uint32_t sysCfg1;
  uint32_t sysStatus1;
  uint32_t pcieInitCfg1;
  uint32_t pcieHimr00;
  uint32_t pcieHisr00;
  uint32_t lbcWatchdog;
  uint8_t chipCut;
  uint8_t hciSel;
  bool efuseAutoloadOk;
};

inline Status readProbeSnapshot(const RegIo &io, ProbeSnapshot *out) {
  if (!out || !io.read16 || !io.read32) return Status::BadArgument;
  memset(out, 0, sizeof(*out));
  out->sysCfg1 = io.read32(io.cookie, kRegSysCfg1);
  if (isDeadMmio32(out->sysCfg1)) {
    out->chipCut = 0xffU;
    return Status::DeadBus;
  }
  out->sysStatus1 = io.read32(io.cookie, kRegSysStatus1);
  if (isDeadMmio32(out->sysStatus1)) {
    out->chipCut = 0xffU;
    return Status::DeadBus;
  }
  out->sysIsoCtrl = io.read16(io.cookie, kRegSysIsoCtrl);
  out->sysFuncEn = io.read16(io.cookie, kRegSysFuncEn);
  out->sysWlEfuseCtrl = io.read16(io.cookie, kRegSysWlEfuseCtrl);
  out->pcieInitCfg1 = io.read32(io.cookie, kRegPcieInitCfg1);
  out->pcieHimr00 = io.read32(io.cookie, kRegPcieHimr00);
  out->pcieHisr00 = io.read32(io.cookie, kRegPcieHisr00);
  out->lbcWatchdog = io.read32(io.cookie, kRegLbcWatchdog);
  out->chipCut = decodeChipCut(out->sysCfg1);
  out->hciSel = static_cast<uint8_t>((out->sysStatus1 >> kSysStatus1HciSelShift) & kSysStatus1HciSelMask);
  out->efuseAutoloadOk = (out->sysWlEfuseCtrl & kSysWlEfuseAutoloadSus) != 0U;
  return Status::Ok;
}

// Phase 2+ helper (also unit-tested in Phase 1): DDV physical efuse dump matching
// Linux rtw89/efuse.c rtw89_dump_physical_efuse_map_ddv() for RTL8852B.
// NOTE: writes AON power-cut and R_AX_EFUSE_CTRL registers, so NOT invoked in
// Phase 1 strictly read-only mode (wifi=1).
inline Status dumpPhysicalEfuseDdv(const RegIo &io, uint8_t chipCut,
                                   uint8_t *outMap, uint32_t dumpAddr,
                                   uint32_t dumpSize, uint32_t pollLimit = 2000U) {
  if (!outMap || dumpSize == 0U || dumpAddr + dumpSize > kEfusePhysicalSize ||
      !io.read8 || !io.read16 || !io.read32 ||
      !io.write8 || !io.write16 || !io.write32 || !io.delayUs) {
    return Status::BadArgument;
  }

  const uint8_t origPmc = io.read8(io.cookie, kRegPmcDbgCtrl2);
  const uint16_t origIso = io.read16(io.cookie, kRegSysIsoCtrl);

  io.write8(io.cookie, kRegPmcDbgCtrl2, static_cast<uint8_t>(origPmc | kPmcDisWrMsk));
  io.write16(io.cookie, kRegSysIsoCtrl, static_cast<uint16_t>(origIso | kSysIsoPwcEv2EfB14));
  io.delayUs(io.cookie, 1000U);
  uint16_t iso = static_cast<uint16_t>((io.read16(io.cookie, kRegSysIsoCtrl) | kSysIsoPwcEv2EfB15) & ~kSysIsoEb2Core);
  io.write16(io.cookie, kRegSysIsoCtrl, iso);
  if (chipCut == 0U) {
    const uint32_t c1 = io.read32(io.cookie, kRegEfuseCtrl1V1);
    io.write32(io.cookie, kRegEfuseCtrl1V1, c1 | kEfuseCtrl1Burst);
  }

  Status result = Status::Ok;
  for (uint32_t i = 0; i < dumpSize; ++i) {
    const uint32_t addr = dumpAddr + i;
    const uint32_t req = (addr << kEfuseCtrlAddrShift) & kEfuseCtrlAddrMask;
    io.write32(io.cookie, kRegEfuseCtrl, req & ~kEfuseCtrlRdy);
    if (io.barrier) io.barrier(io.cookie);
    uint32_t val = 0U;
    bool ready = false;
    for (uint32_t p = 0; p < pollLimit; ++p) {
      val = io.read32(io.cookie, kRegEfuseCtrl);
      if (isDeadMmio32(val)) {
        result = Status::DeadBus;
        break;
      }
      if ((val & kEfuseCtrlRdy) != 0U) {
        ready = true;
        break;
      }
      io.delayUs(io.cookie, 5U);
    }
    if (result != Status::Ok) break;
    if (!ready) {
      result = Status::Timeout;
      break;
    }
    outMap[i] = static_cast<uint8_t>(val & 0xffU);
  }

  if (chipCut == 0U) {
    const uint32_t c1 = io.read32(io.cookie, kRegEfuseCtrl1V1);
    io.write32(io.cookie, kRegEfuseCtrl1V1, c1 & ~kEfuseCtrl1Burst);
  }
  uint16_t isoOff = static_cast<uint16_t>((io.read16(io.cookie, kRegSysIsoCtrl) | kSysIsoEb2Core) & ~kSysIsoPwcEv2EfB15);
  io.write16(io.cookie, kRegSysIsoCtrl, isoOff);
  io.delayUs(io.cookie, 1000U);
  io.write16(io.cookie, kRegSysIsoCtrl, static_cast<uint16_t>(isoOff & ~kSysIsoPwcEv2EfB14));
  io.write8(io.cookie, kRegPmcDbgCtrl2, static_cast<uint8_t>(origPmc & ~kPmcDisWrMsk));
  return result;
}

// Decompress RTL8852B physical efuse map into 2048-byte logical efuse map.
// Matches Linux rtw89/efuse.c rtw89_dump_logical_efuse_map() exact header format.
inline Status decodeLogicalEfuseMap(const uint8_t *phyMap, uint32_t phySize,
                                    uint8_t *logMap, uint32_t logSize,
                                    uint8_t secCtrlSize = kEfuseSecCtrlSize) {
  if (!phyMap || !logMap || logSize == 0U || phySize <= uint32_t(secCtrlSize) * 2U) {
    return Status::BadArgument;
  }
  memset(logMap, 0xff, logSize);
  const uint32_t phyEnd = phySize - secCtrlSize;
  uint32_t phyIdx = secCtrlSize;
  while (phyIdx + 1U < phyEnd) {
    const uint8_t hdr1 = phyMap[phyIdx];
    const uint8_t hdr2 = phyMap[phyIdx + 1U];
    if (hdr1 == 0xffU || hdr2 == 0xffU) break;
    const uint32_t blkIdx = (uint32_t(hdr2 & 0xf0U) >> 4) | (uint32_t(hdr1 & 0x0fU) << 4);
    const uint8_t wordEn = hdr2 & 0x0fU;
    phyIdx += 2U;
    for (uint32_t i = 0; i < 4U; ++i) {
      if ((wordEn & (1U << i)) != 0U) continue;
      const uint32_t logIdx = (blkIdx << 3) + (i << 1);
      if (phyIdx + 2U > phyEnd || logIdx + 2U > logSize) {
        return Status::CorruptEfuse;
      }
      logMap[logIdx] = phyMap[phyIdx];
      logMap[logIdx + 1U] = phyMap[phyIdx + 1U];
      phyIdx += 2U;
    }
  }
  return Status::Ok;
}

struct Rtl8852beEfuseInfo {
  uint8_t mac[6];
  uint8_t rfeType;
  uint8_t xtalK;
  char countryCode[3];
  bool macValid;
};

inline Status parseRtl8852beEfuse(const uint8_t *logMap, uint32_t logSize,
                                  Rtl8852beEfuseInfo *out) {
  if (!logMap || !out || logSize < kEfuseMacOffset + 6U) return Status::BadArgument;
  memset(out, 0, sizeof(*out));
  memcpy(out->mac, logMap + kEfuseMacOffset, 6U);
  out->rfeType = logMap[kEfuseRfeTypeOffset];
  out->xtalK = logMap[kEfuseXtalKOffset];
  const uint8_t c0 = logMap[kEfuseCountryOffset];
  const uint8_t c1 = logMap[kEfuseCountryOffset + 1U];
  out->countryCode[0] = (c0 >= 0x20U && c0 < 0x7fU) ? static_cast<char>(c0) : '0';
  out->countryCode[1] = (c1 >= 0x20U && c1 < 0x7fU) ? static_cast<char>(c1) : '0';
  out->countryCode[2] = '\0';
  out->macValid = isValidMac(out->mac);
  return Status::Ok;
}

} // namespace orin_wifi_rtw89
