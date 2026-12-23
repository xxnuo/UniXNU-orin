// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Host-testable bare-metal Realtek RTL8125B (rev 04, PCI 10ec:8125) and
// Tegra234 SMMU-500 smmu_niso1 core for Jetson AGX Orin 64G.
//
// Register layout verified against nv-tegra:
//   - drivers/linux-nv-oot/drivers/net/ethernet/realtek/r8125/r8125.h & r8125_n.c
//   - kernel/linux-noble/drivers/net/ethernet/realtek/r8169_main.c (RTL_GIGA_MAC_VER_63)
//
// Key RTL8125B differences vs legacy RTL8168/8169:
//   - 0x38 is 32-bit IMR0_8125 (IntrMask_8125), NOT legacy TxPoll.
//   - 0x3c is 32-bit ISR0_8125 (IntrStatus_8125), NOT legacy 16-bit IntrMask/IntrStatus.
//   - 0x90 is TPPOLL_8125 (TxPoll_8125); Queue 0 doorbell writes 16-bit BIT(0) (0x0001).
//   - 0xec is NOT MaxTxPacketSize (MTPS) on RTL8125; left untouched.
//   - MAC OCP 0xeb58 bit 0 selects TX descriptor format:
//       0 = classic 16-byte TxDesc (used here, matching upstream r8169_main.c:3621)
//       1 = new 32-byte TxDesc (used by vendor r8125_n.c with EnableTxNoClose)
//   - PHYstatus (0x6c) is 16-bit on RTL8125 (_2500bpsF = 0x0400, _5000bpsF = 0x1000).
//   - Permanent backup MAC lives at MAC0_BKP (0x19e0..0x19e5).
//   - Full 64-bit DMA addresses are supported via TNPDS (0x20/0x24), RDSAR (0xe4/0xe8),
//     and 64-bit Desc.addr.
//
// No STL, exceptions, or RTTI so this header compiles identically under XNU
// kernel clang (-mgeneral-regs-only) and host g++/clang++ -std=c++17 -Werror.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace orin_rtl8125 {

// Verified Jetson AGX Orin 64G hardware facts (pcie@14100000 / 0001:01:00.0).
static constexpr uint64_t kPcieC1ApplBase = 0x14100000ULL;
static constexpr uint64_t kPcieC1ApplSize = 0x1000ULL;
static constexpr uint32_t kPcieApplPinmux = 0x0000U;
static constexpr uint32_t kPcieApplCtrl = 0x0004U;
static constexpr uint32_t kPcieApplDebug = 0x00d0U;
static constexpr uint32_t kPcieApplPinmuxPexRst = 1U << 0; // 1 = PERST# deasserted
static constexpr uint32_t kPcieApplCtrlLtssmEn = 1U << 7;  // 1 = LTSSM enabled

static constexpr uint64_t kPcieC1CfgBase = 0x30000000ULL;
static constexpr uint64_t kPcieC1CfgSize = 0x1000ULL;
static constexpr uint64_t kPcieC1EcamBus1Base = 0x20b0100000ULL;
static constexpr uint64_t kPcieC1EcamBus1Size = 0x1000ULL;
static constexpr uint64_t kPcieC1DbiBase = 0x30080000ULL;
static constexpr uint64_t kPcieC1DbiSize = 0x1000ULL;
static constexpr uint32_t kPcieDbiMemoryBaseOff = 0x0020U;

static constexpr uint32_t kPciRegVendorDevice = 0x00U;
static constexpr uint32_t kPciRegCommand = 0x04U;
static constexpr uint32_t kPciRegRevClass = 0x08U;
static constexpr uint32_t kPciRegBar2Low = 0x18U;
static constexpr uint32_t kPciRegBar2High = 0x1cU;
static constexpr uint16_t kPciCmdMemSpace = 1U << 1;
static constexpr uint16_t kPciCmdBusMaster = 1U << 2;
static constexpr uint16_t kPciCmdIntxDisable = 1U << 10;

static constexpr uint16_t kPciVendorRealtek = 0x10ecU;
static constexpr uint16_t kPciDeviceRtl8125 = 0x8125U;
static constexpr uint32_t kPciVidDidRtl8125 =
    (uint32_t(kPciDeviceRtl8125) << 16) | uint32_t(kPciVendorRealtek);

static constexpr uint64_t kRtl8125Bar2Default = 0x20a8000000ULL;
static constexpr uint64_t kRtl8125Bar2Size = 0x10000ULL; // 64 KiB
static constexpr uint64_t kRtl8125Bar4Default = 0x20a8010000ULL;
static constexpr uint64_t kRtl8125Bar4Size = 0x4000ULL; // 16 KiB MSI-X
static constexpr uint64_t kRtl8125MinCpuBar = 0x2000000000ULL;

// SMMU-500 smmu_niso1 owning PCIe C1 (pcie@14100000, TEGRA234_SID_PCIE1 = 0x05).
static constexpr uint64_t kSmmuNiso1Base = 0x08000000ULL;
static constexpr uint64_t kSmmuMapBytes = 0x10000ULL;
static constexpr uint16_t kPcieC1StreamId = 0x05U;

// SMMUv2 / ARM MMU-500 global register offsets (matching TegraNvmeCore.h).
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

// RTL8125B MMIO registers (BAR2).
enum RtlReg : uint32_t {
  kRegMac0 = 0x0000U,
  kRegMac4 = 0x0004U,
  kRegMar0 = 0x0008U,
  kRegMar4 = 0x000cU,
  kRegTnpdsLow = 0x0020U,
  kRegTnpdsHigh = 0x0024U,
  kRegIntCfg0 = 0x0034U,
  kRegChipCmd = 0x0037U,
  kRegImr0 = 0x0038U,      // 32-bit IntrMask_8125 (NOT legacy TxPoll)
  kRegIsr0 = 0x003cU,      // 32-bit IntrStatus_8125 (NOT legacy 16-bit IMR/ISR)
  kRegTxConfig = 0x0040U,
  kRegRxConfig = 0x0044U,
  kRegCfg9346 = 0x0050U,
  kRegConfig1 = 0x0052U,
  kRegConfig3 = 0x0054U,
  kRegTdfnr = 0x0057U,
  kRegPhyStatus = 0x006cU, // 16-bit on RTL8125
  kRegTpPoll = 0x0090U,    // TPPOLL_8125 (16-bit BIT(0) doorbell for queue 0)
  kRegMacOcp = 0x00b0U,    // OCPDR (32-bit MAC OCP access)
  kRegDllpr = 0x00d0U,
  kRegMcuCmd = 0x00d3U,
  kRegRxDescV4Ctrl = 0x00d8U,
  kRegRxMaxSize = 0x00daU, // 16-bit RMS
  kRegCPlusCmd = 0x00e0U,  // 16-bit
  kRegIntrMitigate = 0x00e2U,
  kRegRdsarLow = 0x00e4U,
  kRegRdsarHigh = 0x00e8U,
  kRegMisc = 0x00f0U,      // 32-bit; RXDV_GATED_EN = BIT(19)
  kRegTcamEnable = 0x0382U,
  kRegIntMitiBase = 0x0a00U,
  kRegIntMitiEnd = 0x0b00U,
  kRegImrV2Clear = 0x0d00U,
  kRegIsrV2 = 0x0d04U,
  kRegImrV2Set = 0x0d0cU,
  kRegExtRxCtrl = 0x1880U,
  kRegMac0Backup = 0x19e0U, // MAC0_BKP / BACKUP_ADDR0_8125
  kRegRssCtrl = 0x4500U,
  kRegQNumCtrl = 0x4800U,
  kRegEeeTxIdleTimer = 0x6048U,
};

// ChipCmd (0x37) bits.
static constexpr uint8_t kCmdStopReq = 0x80U;
static constexpr uint8_t kCmdReset = 0x10U;
static constexpr uint8_t kCmdRxEnb = 0x08U;
static constexpr uint8_t kCmdTxEnb = 0x04U;
static constexpr uint8_t kCmdRxBufEmpty = 0x01U;

// TPPOLL_8125 (0x90) bits.
static constexpr uint16_t kTpPollQ0 = 0x0001U;

// ISR0_8125 (0x3c) bits used for status/link checks.
static constexpr uint32_t kIsrRxOk = 0x0001U;
static constexpr uint32_t kIsrRxErr = 0x0002U;
static constexpr uint32_t kIsrTxOk = 0x0004U;
static constexpr uint32_t kIsrTxErr = 0x0008U;
static constexpr uint32_t kIsrRxDescUnavail = 0x0010U;
static constexpr uint32_t kIsrLinkChg = 0x0020U;
static constexpr uint32_t kIsrSysErr = 0x8000U;

// Cfg9346 (0x50) bits.
static constexpr uint8_t kCfg9346Lock = 0x00U;
static constexpr uint8_t kCfg9346Unlock = 0xc0U;

// Config1 (0x52) / Config3 (0x54) bits.
static constexpr uint8_t kCfg1SpeedDown = 1U << 4;
static constexpr uint8_t kCfg3RdyToL23 = 1U << 1;

// MCU (0xd3) / IntrMitigate (0xe2) / MISC (0xf0) / RxDescV4Ctrl (0xd8) bits.
static constexpr uint8_t kMcuTxEmpty = 1U << 5;
static constexpr uint8_t kMcuRxEmpty = 1U << 4;
static constexpr uint8_t kMcuRxTxEmpty = kMcuTxEmpty | kMcuRxEmpty;
static constexpr uint16_t kIntrMitRxTxEmptyMask = 0x0103U;
static constexpr uint32_t kMiscRxdvGatedEn = 1U << 19;
static constexpr uint8_t kRxDescV4Enable0 = 1U << 1;

// MACOCP (0xb0) write flag.
static constexpr uint32_t kOcpFlagWrite = 0x80000000U;

// TxConfig (0x40) XID & setup bits.
static constexpr uint32_t kTxCfgXidShift = 20U;
static constexpr uint32_t kTxCfgXidMask = 0x7cfU;
static constexpr uint32_t kTxCfgXid8125A = 0x609U;
static constexpr uint32_t kTxCfgXid8125B = 0x641U;
static constexpr uint32_t kTcrAutoFifo = 1U << 7;
static constexpr uint32_t kTcrDmaBurstUnlimited = 7U << 8;
static constexpr uint32_t kTcrInterFrameGap3 = 3U << 24;
static constexpr uint32_t kTcrDefault8125 =
    kTcrDmaBurstUnlimited | kTcrInterFrameGap3 | kTcrAutoFifo;

// RxConfig (0x44) bits.
static constexpr uint32_t kRcrAcceptAllPhys = 0x01U;
static constexpr uint32_t kRcrAcceptMyPhys = 0x02U;
static constexpr uint32_t kRcrAcceptMulticast = 0x04U;
static constexpr uint32_t kRcrAcceptBroadcast = 0x08U;
static constexpr uint32_t kRcrAcceptRunt = 0x10U;
static constexpr uint32_t kRcrAcceptErr = 0x20U;
static constexpr uint32_t kRcrAcceptOkMask = 0x0fU;
static constexpr uint32_t kRcrAcceptMask = 0x3fU;
static constexpr uint32_t kRcrDmaBurstUnlimited = 7U << 8;
static constexpr uint32_t kRcrPauseSlotOn = 1U << 11;
static constexpr uint32_t kRcrVlanInner8125 = 1U << 22;
static constexpr uint32_t kRcrVlanOuter8125 = 1U << 23;
static constexpr uint32_t kRcrEnableRxDescV3 = 1U << 24;
static constexpr uint32_t kRcrFetchDflt8125 = 8U << 27;

// PHYstatus (0x6c, 16-bit) bits.
static constexpr uint16_t kPhyFullDup = 0x0001U;
static constexpr uint16_t kPhyLinkStatus = 0x0002U;
static constexpr uint16_t kPhy10Mbps = 0x0004U;
static constexpr uint16_t kPhy100Mbps = 0x0008U;
static constexpr uint16_t kPhy1000MbpsF = 0x0010U;
static constexpr uint16_t kPhy2500MbpsF = 0x0400U;
static constexpr uint16_t kPhy5000MbpsF = 0x1000U;

// Classic 16-byte TX/RX descriptor flags (MAC OCP 0xeb58 bit 0 = 0).
static constexpr uint32_t kDescOwn = 1U << 31;
static constexpr uint32_t kDescRingEnd = 1U << 30;
static constexpr uint32_t kDescFirstFrag = 1U << 29;
static constexpr uint32_t kDescLastFrag = 1U << 28;
static constexpr uint32_t kRxDescRwt = 1U << 22;
static constexpr uint32_t kRxDescRes = 1U << 21;
static constexpr uint32_t kRxDescRunt = 1U << 20;
static constexpr uint32_t kRxDescCrc = 1U << 19;
static constexpr uint32_t kRxDescLenMask = 0x3fffU;
static constexpr uint32_t kRxDescVlanTag = 1U << 16; // opts2

// Frame & ring geometry.
static constexpr uint32_t kEthHeaderBytes = 14U;
static constexpr uint32_t kEthMtuBytes = 1500U;
static constexpr uint32_t kEthVlanBytes = 4U;
static constexpr uint32_t kEthFcsBytes = 4U;
static constexpr uint32_t kEthMinFrameBytes = 60U;
static constexpr uint32_t kEthMaxWireNoFcs = kEthMtuBytes + kEthHeaderBytes + kEthVlanBytes; // 1518
static constexpr uint32_t kEthMaxFrameBytes = kEthMaxWireNoFcs + kEthFcsBytes; // 1522 (0x05f2)
static constexpr uint32_t kRxMaxSizeReg = kEthMaxFrameBytes + 1U;              // 1523 (0x05f3)
static constexpr uint32_t kTxDescCount = 64U;
static constexpr uint32_t kRxDescCount = 64U;
static constexpr uint32_t kBufferStride = 2048U; // >= 8B RX align & >= 64B cacheline isolated
static constexpr uint32_t kRingAlignBytes = 256U;
static constexpr uint32_t kCpuPageSize16K = 16384U;

struct Desc {
  uint32_t opts1;
  uint32_t opts2;
  uint64_t addr;
};
static_assert(sizeof(Desc) == 16, "RTL8125 classic TxDesc/RxDesc must be 16 bytes");

enum class Status : uint32_t {
  Ok = 0,
  BadArgument,
  InvalidAddress,
  Unsupported,
  Ambiguous,
  Timeout,
  RingFull,
  FrameTooLarge,
  IoError,
};

inline void dmaFullBarrier() {
#if defined(__aarch64__)
  __asm__ volatile("dsb sy" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

inline bool isPowerOfTwo(uint32_t v) {
  return v != 0U && (v & (v - 1U)) == 0U;
}

inline bool pcieC1ApplReady(uint32_t pinmux, uint32_t ctrl) {
  return (pinmux & kPcieApplPinmuxPexRst) != 0U &&
         (ctrl & kPcieApplCtrlLtssmEn) != 0U;
}

inline bool isValidBar2Base(uint64_t addr) {
  return addr >= kRtl8125MinCpuBar &&
         addr != UINT64_MAX &&
         (addr & (kRtl8125Bar2Size - 1ULL)) == 0ULL;
}

inline bool isRtl8125Xid(uint32_t txConfig) {
  if (txConfig == 0xffffffffU) return false;
  const uint32_t xid = (txConfig >> kTxCfgXidShift) & kTxCfgXidMask;
  return xid == kTxCfgXid8125B || xid == kTxCfgXid8125A;
}

inline uint32_t paddedFrameLen(uint32_t len) {
  return (len < kEthMinFrameBytes) ? kEthMinFrameBytes : len;
}

inline bool isValidMac(const uint8_t mac[6]) {
  if (!mac) return false;
  uint8_t orAll = 0;
  uint8_t andAll = 0xffU;
  for (unsigned i = 0; i < 6U; ++i) {
    orAll |= mac[i];
    andAll &= mac[i];
  }
  if (orAll == 0U || andAll == 0xffU) return false;
  if ((mac[0] & 0x01U) != 0U) return false; // reject multicast/broadcast
  return true;
}

// Tegra234 SMMU-500 (smmu_niso1 @ 0x08000000) stream inspection and bypass helper.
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

// Explicit bypass programming matching TegraNvmeCore.h EXIDVALID sequencing,
// with barrier() and readback verification.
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
  // Refuse to clobber a shared masked SMR entry matching other streams.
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

// Register I/O abstraction for host unit testing and kernel MMIO.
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

inline uint16_t macOcpRead(const RegIo &io, uint32_t reg) {
  if (reg & 0xffff0001U) return 0;
  io.write32(io.cookie, kRegMacOcp, reg << 15);
  return static_cast<uint16_t>(io.read32(io.cookie, kRegMacOcp) & 0xffffU);
}

inline void macOcpWrite(const RegIo &io, uint32_t reg, uint16_t data) {
  if (reg & 0xffff0001U) return;
  io.write32(io.cookie, kRegMacOcp, kOcpFlagWrite | (reg << 15) | uint32_t(data));
}

inline void macOcpModify(const RegIo &io, uint32_t reg, uint16_t clearMask, uint16_t setBits) {
  const uint16_t cur = macOcpRead(io, reg);
  macOcpWrite(io, reg, static_cast<uint16_t>((cur & ~clearMask) | setBits));
}

inline bool readMacFromOffset(const RegIo &io, uint32_t baseOff, uint8_t out[6]) {
  for (unsigned i = 0; i < 6U; ++i) {
    out[i] = io.read8(io.cookie, baseOff + i);
  }
  return isValidMac(out);
}

inline bool readMacAddress(const RegIo &io, uint8_t out[6], const uint8_t fallback[6],
                           bool *usedFallback) {
  if (!out) return false;
  if (usedFallback) *usedFallback = false;
  if (readMacFromOffset(io, kRegMac0Backup, out)) return true;
  if (readMacFromOffset(io, kRegMac0, out)) return true;
  if (fallback && isValidMac(fallback)) {
    memcpy(out, fallback, 6);
    if (usedFallback) *usedFallback = true;
    return true;
  }
  memset(out, 0, 6);
  return false;
}

inline void programMacAddress(const RegIo &io, const uint8_t mac[6]) {
  if (!mac || !isValidMac(mac)) return;
  const uint32_t lo = uint32_t(mac[0]) | (uint32_t(mac[1]) << 8) |
                      (uint32_t(mac[2]) << 16) | (uint32_t(mac[3]) << 24);
  const uint32_t hi = uint32_t(mac[4]) | (uint32_t(mac[5]) << 8);
  io.write32(io.cookie, kRegMac4, hi);
  (void)io.read32(io.cookie, kRegMac4);
  io.write32(io.cookie, kRegMac0, lo);
  (void)io.read32(io.cookie, kRegMac0);
}

inline uint32_t buildRxConfig(bool promisc, bool allMulti, bool broadcast = true) {
  uint32_t rcr = kRcrFetchDflt8125 | kRcrDmaBurstUnlimited | kRcrPauseSlotOn | kRcrAcceptMyPhys;
  if (broadcast) rcr |= kRcrAcceptBroadcast;
  if (allMulti) rcr |= kRcrAcceptMulticast;
  if (promisc) rcr |= kRcrAcceptAllPhys;
  return rcr;
}

inline void decodePhyLinkStatus(uint16_t phyStatus, bool *linkUp, uint64_t *speedBps,
                                bool *fullDuplex) {
  const bool up = (phyStatus != 0xffffU) && ((phyStatus & kPhyLinkStatus) != 0U);
  if (linkUp) *linkUp = up;
  if (!up) {
    if (speedBps) *speedBps = 0ULL;
    if (fullDuplex) *fullDuplex = false;
    return;
  }
  uint64_t bps = 10000000ULL;
  if (phyStatus & kPhy5000MbpsF) {
    bps = 5000000000ULL;
  } else if (phyStatus & kPhy2500MbpsF) {
    bps = 2500000000ULL;
  } else if (phyStatus & kPhy1000MbpsF) {
    bps = 1000000000ULL;
  } else if (phyStatus & kPhy100Mbps) {
    bps = 100000000ULL;
  } else if (phyStatus & kPhy10Mbps) {
    bps = 10000000ULL;
  }
  const bool fd = ((phyStatus & (kPhyFullDup | kPhy1000MbpsF | kPhy2500MbpsF | kPhy5000MbpsF)) != 0U);
  if (speedBps) *speedBps = bps;
  if (fullDuplex) *fullDuplex = fd;
}

inline Status resetChip(const RegIo &io, uint32_t maxPolls = 1000U) {
  io.write8(io.cookie, kRegChipCmd, kCmdReset);
  if (io.barrier) io.barrier(io.cookie);
  for (uint32_t i = 0; i < maxPolls; ++i) {
    if ((io.read8(io.cookie, kRegChipCmd) & kCmdReset) == 0U) return Status::Ok;
    if (io.delayUs) io.delayUs(io.cookie, 100U);
  }
  return Status::Timeout;
}

inline void quiesceChip(const RegIo &io, uint32_t maxPolls = 200U) {
  io.write32(io.cookie, kRegImr0, 0U);
  io.write32(io.cookie, kRegIsr0, 0xffffffffU);
  io.write32(io.cookie, kRegRxConfig, io.read32(io.cookie, kRegRxConfig) & ~kRcrAcceptMask);
  io.write32(io.cookie, kRegMisc, io.read32(io.cookie, kRegMisc) | kMiscRxdvGatedEn);
  if (io.delayUs) io.delayUs(io.cookie, 2000U);
  io.write8(io.cookie, kRegChipCmd, static_cast<uint8_t>(io.read8(io.cookie, kRegChipCmd) | kCmdStopReq));
  for (uint32_t i = 0; i < maxPolls; ++i) {
    const uint8_t mcu = io.read8(io.cookie, kRegMcuCmd);
    const uint16_t mit = io.read16(io.cookie, kRegIntrMitigate);
    if ((mcu & kMcuRxTxEmpty) == kMcuRxTxEmpty && (mit & kIntrMitRxTxEmptyMask) == kIntrMitRxTxEmptyMask) {
      break;
    }
    if (io.delayUs) io.delayUs(io.cookie, 50U);
  }
  if (io.barrier) io.barrier(io.cookie);
}

// Execute verified RTL8125B rev 04 (RTL_GIGA_MAC_VER_63) initialization in polling
// mode with classic 16-byte TX/RX descriptors. Leaves IMR0_8125 masked (0).
inline Status initHardware(const RegIo &io, uint64_t txRingPhys, uint64_t rxRingPhys,
                           const uint8_t mac[6], bool promisc, bool allMulti) {
  if (!txRingPhys || !rxRingPhys ||
      (txRingPhys & (kRingAlignBytes - 1U)) != 0ULL ||
      (rxRingPhys & (kRingAlignBytes - 1U)) != 0ULL) {
    return Status::InvalidAddress;
  }

  quiesceChip(io);
  const Status rst = resetChip(io);
  if (rst != Status::Ok) return rst;

  io.write8(io.cookie, kRegCfg9346, kCfg9346Unlock);

  // Disable interrupt coalescing and clear IMR0/ISR0 (polling mode).
  io.write32(io.cookie, kRegImr0, 0U);
  io.write32(io.cookie, kRegIsr0, 0xffffffffU);
  for (uint32_t off = kRegIntMitiBase; off < kRegIntMitiEnd; off += 4U) {
    io.write32(io.cookie, off, 0U);
  }

  // Keep CPlusCmd clean (no hardware VLAN stripping, no RxChkSum).
  io.write16(io.cookie, kRegCPlusCmd, 0U);

  // Disable L2/L3 entry workaround, TCAM defaults, RSS off, single TX/RX queue.
  io.write8(io.cookie, kRegConfig3, static_cast<uint8_t>(io.read8(io.cookie, kRegConfig3) & ~kCfg3RdyToL23));
  io.write16(io.cookie, kRegTcamEnable, 0x221bU);
  io.write8(io.cookie, kRegRssCtrl, 0U);
  io.write16(io.cookie, kRegQNumCtrl, 0U);

  // RTL8125B common MAC OCP setup (matches r8169_main.c:3600-3659).
  macOcpModify(io, 0xd40aU, 0x0010U, 0x0000U); // disable UPS
  io.write8(io.cookie, kRegConfig1, static_cast<uint8_t>(io.read8(io.cookie, kRegConfig1) & ~kCfg1SpeedDown));
  macOcpWrite(io, 0xc140U, 0xffffU);
  macOcpWrite(io, 0xc142U, 0xffffU);
  macOcpModify(io, 0xd3e2U, 0x0fffU, 0x03a9U);
  macOcpModify(io, 0xd3e4U, 0x00ffU, 0x0000U);
  macOcpModify(io, 0xe860U, 0x0000U, 0x0080U);
  macOcpModify(io, 0xeb58U, 0x0001U, 0x0000U); // classic 16-byte TX descriptor format
  macOcpModify(io, 0xe614U, 0x0700U, 0x0200U); // RTL8125B (VER_63)
  macOcpModify(io, 0xe63eU, 0x0c30U, 0x0000U); // RTL8125B (VER_63)
  macOcpModify(io, 0xc0b4U, 0x0000U, 0x000cU);
  macOcpModify(io, 0xeb6aU, 0x00ffU, 0x0033U);
  macOcpModify(io, 0xeb50U, 0x03e0U, 0x0040U);
  macOcpModify(io, 0xe056U, 0x00f0U, 0x0000U);
  macOcpModify(io, 0xe040U, 0x1000U, 0x0000U);
  macOcpModify(io, 0xea1cU, 0x0003U, 0x0001U);
  macOcpModify(io, 0xe0c0U, 0x4f0fU, 0x4403U);
  macOcpModify(io, 0xe052U, 0x0080U, 0x0068U);
  macOcpModify(io, 0xd430U, 0x0fffU, 0x047fU);
  macOcpModify(io, 0xea1cU, 0x0004U, 0x0000U);
  macOcpModify(io, 0xeb54U, 0x0000U, 0x0001U);
  if (io.delayUs) io.delayUs(io.cookie, 1U);
  macOcpModify(io, 0xeb54U, 0x0001U, 0x0000U);
  io.write16(io.cookie, kRegExtRxCtrl, static_cast<uint16_t>(io.read16(io.cookie, kRegExtRxCtrl) & ~0x0030U));
  macOcpWrite(io, 0xe098U, 0xc302U);
  for (uint32_t i = 0; i < 1000U; ++i) {
    if ((macOcpRead(io, 0xe00eU) & (1U << 13)) == 0U) break;
    if (io.delayUs) io.delayUs(io.cookie, 10U);
  }
  io.write16(io.cookie, kRegEeeTxIdleTimer, static_cast<uint16_t>(kEthMtuBytes + kEthHeaderBytes + 0x20U));
  macOcpModify(io, 0xe040U, 0x0000U, 0x0003U);

  // Clear RXDV gate and keep RX descriptor format at V1 (16-byte).
  io.write32(io.cookie, kRegMisc, io.read32(io.cookie, kRegMisc) & ~kMiscRxdvGatedEn);
  io.write8(io.cookie, kRegRxDescV4Ctrl, static_cast<uint8_t>(io.read8(io.cookie, kRegRxDescV4Ctrl) & ~kRxDescV4Enable0));

  // RMS + 64-bit descriptor ring base addresses (High before Low, per r8169).
  io.write16(io.cookie, kRegRxMaxSize, static_cast<uint16_t>(kRxMaxSizeReg));
  if (mac && isValidMac(mac)) {
    programMacAddress(io, mac);
  }
  io.write32(io.cookie, kRegTnpdsHigh, static_cast<uint32_t>(txRingPhys >> 32));
  io.write32(io.cookie, kRegTnpdsLow, static_cast<uint32_t>(txRingPhys));
  io.write32(io.cookie, kRegRdsarHigh, static_cast<uint32_t>(rxRingPhys >> 32));
  io.write32(io.cookie, kRegRdsarLow, static_cast<uint32_t>(rxRingPhys));

  // Lock protected config registers and commit.
  io.write8(io.cookie, kRegCfg9346, kCfg9346Lock);
  (void)io.read8(io.cookie, kRegCfg9346);
  if (io.barrier) io.barrier(io.cookie);

  // Enable TX/RX engines, TxConfig, multicast filter, RxConfig.
  io.write8(io.cookie, kRegChipCmd, static_cast<uint8_t>(kCmdTxEnb | kCmdRxEnb));
  io.write32(io.cookie, kRegTxConfig, kTcrDefault8125);
  io.write32(io.cookie, kRegMar4, 0xffffffffU);
  io.write32(io.cookie, kRegMar0, 0xffffffffU);
  io.write32(io.cookie, kRegRxConfig, buildRxConfig(promisc, allMulti));

  // Keep polling mode (all interrupts masked) and clear any latched status.
  io.write32(io.cookie, kRegImr0, 0U);
  io.write32(io.cookie, kRegIsr0, 0xffffffffU);
  if (io.barrier) io.barrier(io.cookie);
  return Status::Ok;
}

// Pure TX/RX ring state machine using monotonic uint32_t indices.
struct RingState {
  uint32_t txCount;
  uint32_t rxCount;
  uint32_t txCur;
  uint32_t txDirty;
  uint32_t rxCur;
};

inline Status initRingState(RingState *r, uint32_t txCount, uint32_t rxCount) {
  if (!r || !isPowerOfTwo(txCount) || !isPowerOfTwo(rxCount)) {
    return Status::BadArgument;
  }
  r->txCount = txCount;
  r->rxCount = rxCount;
  r->txCur = 0U;
  r->txDirty = 0U;
  r->rxCur = 0U;
  return Status::Ok;
}

inline void initTxRing(Desc *txDescs, uint32_t count) {
  if (!txDescs || count == 0U) return;
  memset(txDescs, 0, size_t(count) * sizeof(Desc));
  txDescs[count - 1U].opts1 = kDescRingEnd;
}

inline void initRxRing(Desc *rxDescs, uint32_t count, uint64_t bufBasePhys,
                       uint32_t bufStride, uint32_t rxBufLen) {
  if (!rxDescs || count == 0U) return;
  const uint32_t lenField = rxBufLen & kRxDescLenMask;
  for (uint32_t i = 0; i < count; ++i) {
    rxDescs[i].opts2 = 0U;
    rxDescs[i].addr = bufBasePhys + uint64_t(i) * uint64_t(bufStride);
    rxDescs[i].opts1 = kDescOwn | ((i == count - 1U) ? kDescRingEnd : 0U) | lenField;
  }
}

inline uint32_t txSlotsAvailable(const RingState &r) {
  const uint32_t inFlight = r.txCur - r.txDirty;
  return (inFlight >= r.txCount) ? 0U : (r.txCount - inFlight);
}

inline uint32_t txSlotIndex(const RingState &r, uint32_t counter) {
  return counter & (r.txCount - 1U);
}

inline uint32_t rxSlotIndex(const RingState &r, uint32_t counter) {
  return counter & (r.rxCount - 1U);
}

inline uint32_t readDescU32(const uint32_t *p) {
  return *reinterpret_cast<volatile const uint32_t *>(p);
}

inline void writeDescU32(uint32_t *p, uint32_t v) {
  *reinterpret_cast<volatile uint32_t *>(p) = v;
}

inline void writeDescU64(uint64_t *p, uint64_t v) {
  *reinterpret_cast<volatile uint64_t *>(p) = v;
}

// Fill TX descriptor without setting DescOwn yet so caller can copy payload and
// flush cache first, then call commitTxDesc().
inline Status prepareTxDesc(Desc *txDescs, RingState &r, uint64_t bufPhys,
                            uint32_t frameLen, uint32_t *outSlot, uint32_t *outWireLen) {
  if (!txDescs || !outSlot || !outWireLen || frameLen == 0U) return Status::BadArgument;
  if (frameLen > kEthMaxWireNoFcs) return Status::FrameTooLarge;
  if (!bufPhys) return Status::InvalidAddress;
  if (txSlotsAvailable(r) == 0U) return Status::RingFull;

  const uint32_t slot = txSlotIndex(r, r.txCur);
  const uint32_t wireLen = paddedFrameLen(frameLen);
  const uint32_t eor = (slot == r.txCount - 1U) ? kDescRingEnd : 0U;
  writeDescU64(&txDescs[slot].addr, bufPhys);
  writeDescU32(&txDescs[slot].opts2, 0U);
  writeDescU32(&txDescs[slot].opts1, eor | kDescFirstFrag | kDescLastFrag | (wireLen & kRxDescLenMask));

  *outSlot = slot;
  *outWireLen = wireLen;
  return Status::Ok;
}

inline void commitTxDesc(Desc *txDescs, RingState &r, uint32_t slot) {
  const uint32_t cur = readDescU32(&txDescs[slot].opts1);
  dmaFullBarrier();
  writeDescU32(&txDescs[slot].opts1, cur | kDescOwn);
  dmaFullBarrier();
  r.txCur += 1U;
}

inline uint32_t reclaimTxDescs(Desc *txDescs, RingState &r) {
  uint32_t reclaimed = 0U;
  while (r.txDirty != r.txCur) {
    const uint32_t slot = txSlotIndex(r, r.txDirty);
    const uint32_t opts1 = readDescU32(&txDescs[slot].opts1);
    if (opts1 & kDescOwn) break;
    writeDescU32(&txDescs[slot].opts1, (slot == r.txCount - 1U) ? kDescRingEnd : 0U);
    writeDescU32(&txDescs[slot].opts2, 0U);
    r.txDirty += 1U;
    reclaimed += 1U;
  }
  return reclaimed;
}

inline bool shouldKickTxDoorbell(uint32_t reclaimed, const RingState &r) {
  return reclaimed > 0U && r.txCur != r.txDirty;
}

// Inspect an RX descriptor. Returns false if still owned by hardware.
// On true, sets *outError for bad/fragmented/runt/oversized frames, or
// populates *outFrameLen with Ethernet payload length excluding 4-byte FCS.
inline bool rxFrameInfo(const Desc &d, uint32_t maxBufLen, uint32_t *outFrameLen, bool *outError) {
  const uint32_t opts1 = readDescU32(&d.opts1);
  if (opts1 & kDescOwn) return false;
  dmaFullBarrier();
  const uint32_t rawLen = opts1 & kRxDescLenMask;
  const bool fragErr = ((opts1 & (kDescFirstFrag | kDescLastFrag)) != (kDescFirstFrag | kDescLastFrag));
  const bool hwErr = (opts1 & kRxDescRes) != 0U;
  const bool lenErr = rawLen < (kEthHeaderBytes + kEthFcsBytes) || rawLen > maxBufLen;
  if (hwErr || fragErr || lenErr) {
    if (outError) *outError = true;
    if (outFrameLen) *outFrameLen = 0U;
    return true;
  }
  if (outError) *outError = false;
  if (outFrameLen) *outFrameLen = rawLen - kEthFcsBytes;
  return true;
}

inline void recycleRxDesc(Desc &d, bool isLast, uint64_t bufPhys, uint32_t rxBufLen) {
  writeDescU64(&d.addr, bufPhys);
  writeDescU32(&d.opts2, 0U);
  dmaFullBarrier();
  writeDescU32(&d.opts1, kDescOwn | (isLast ? kDescRingEnd : 0U) | (rxBufLen & kRxDescLenMask));
  dmaFullBarrier();
}

} // namespace orin_rtl8125
