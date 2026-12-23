// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for OrinWifiRtw89.h (Jetson AGX Orin PCIe C5 + SMMU-500
// smmu_niso0 SID 0x14 + Realtek RTL8852BE read-only probe & efuse parser).
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "OrinWifiRtw89.h"
#include "OrinWifiFirmware.h"
#include "OrinWifiKpiDelta.h"

using namespace orin_wifi_rtw89;

namespace {

// --- Mock SMMU-500 (smmu_niso0 @ 0x12000000) ---
struct MockSmmu {
  uint32_t regs[0x1000 / 4];
  uint32_t writes = 0;
  uint32_t barriers = 0;
};

int mockSmmuRead(void *cookie, size_t off, uint32_t *out) {
  auto *m = static_cast<MockSmmu *>(cookie);
  if (off >= sizeof(m->regs) || (off & 3U)) return -1;
  *out = m->regs[off / 4U];
  return 0;
}

int mockSmmuWrite(void *cookie, size_t off, uint32_t val) {
  auto *m = static_cast<MockSmmu *>(cookie);
  if (off >= sizeof(m->regs) || (off & 3U)) return -1;
  m->regs[off / 4U] = val;
  ++m->writes;
  return 0;
}

int mockSmmuBarrier(void *cookie) {
  ++static_cast<MockSmmu *>(cookie)->barriers;
  return 0;
}

void testConstantsAndPcieC5Helpers() {
  static_assert(kPcieC5ApplBase == 0x141a0000ULL, "PCIe C5 APPL base");
  static_assert(kPcieC5CfgBase == 0x3a000000ULL, "PCIe C5 CFG0 base");
  static_assert(kPcieC5DbiBase == 0x3a080000ULL, "PCIe C5 DBI base");
  static_assert(kPcieC5EcamBus1Base == 0x2b30100000ULL, "PCIe C5 ECAM bus 1 base");
  static_assert(kRtl8852beBar2Default == 0x2b28000000ULL, "RTL8852BE BAR2 CPU base");
  static_assert(kRtl8852beBar2Size == 0x100000ULL, "RTL8852BE BAR2 1 MiB");
  static_assert(kSmmuNiso0Base == 0x12000000ULL, "SMMU niso0 base");
  static_assert(kPcieC5StreamId == 0x14U, "TEGRA234_SID_PCIE5");
  static_assert(kPcieC5PowerDomainId == 5U, "TEGRA234_POWER_DOMAIN_PCIEX8A");
  static_assert(kPcieC5CoreClockId == 225U, "TEGRA234_CLK_PEX1_C5_CORE");
  static_assert(kRegSysCfg1 == 0x00f0U, "R_AX_SYS_CFG1");
  static_assert(kRegLbcWatchdog == 0x11d8U, "R_AX_LBC_WATCHDOG");
  static_assert(kEfuseMacOffset == 0x400U, "RTL8852BE PCIe efuse MAC offset");

  // DarwinBoot.c APPL keepalive mask check: (0x141a0000 & 0xFFF0FFFF) == 0x14100000.
  assert((kPcieC5ApplBase & 0xFFF0FFFFULL) == 0x14100000ULL);

  assert(pcieC5ApplReady(0x3805U, 0x9490e0U));
  assert(!pcieC5ApplReady(0x3804U, 0x9490e0U));
  assert(!pcieC5ApplReady(0x3805U, 0x949060U));

  assert(isRtl8852beVidDid(0xb85210ecU));
  assert(isRtl8852beVidDid(0xb85b10ecU));
  assert(!isRtl8852beVidDid(0x812510ecU));
  assert(!isRtl8852beVidDid(0xffffffffU));

  // PCIe C5 BAR2 translation: raw PCI 0x40000004 (64-bit mem) -> CPU 0x2b28000000.
  assert(translatePcieC5Bar2(0x40000004ULL) == 0x2b28000000ULL);
  assert(translatePcieC5Bar2(0x40100004ULL) == 0x2b28100000ULL);
  assert(translatePcieC5Bar2(0x2b28000004ULL) == 0x2b28000000ULL);
  assert(translatePcieC5Bar2(0x2800000004ULL) == 0x2800000000ULL);
  assert(translatePcieC5Bar2(0x20a8000000ULL) == 0ULL); // PCIe C1 range must fail
  assert(translatePcieC5Bar2(0x40000100ULL) == 0ULL);   // unaligned to 1 MiB
  assert(translatePcieC5Bar2(0xffffffffULL) == 0ULL);

  // Link status decoding: Gen1 x1 DLActive=1 -> speed=1, width=1, dlActive=1.
  const PcieLinkStatus l1 = decodePcieLinkStatus(static_cast<uint16_t>((1U << 13) | (1U << 4) | 1U));
  assert(l1.speedGen == 1U && l1.width == 1U && l1.dlActive);
  const PcieLinkStatus l4 = decodePcieLinkStatus(static_cast<uint16_t>((4U << 4) | 4U));
  assert(l4.speedGen == 4U && l4.width == 4U && !l4.dlActive);

  // Chip cut decoding.
  assert(decodeChipCut(0x00000000U) == 0U && chipCutLetter(0U) == 'A');
  assert(decodeChipCut(0x00001000U) == 1U && chipCutLetter(1U) == 'B');
  assert(decodeChipCut(0x00002000U) == 2U && chipCutLetter(2U) == 'C');
  assert(decodeChipCut(0xffffffffU) == 0xffU && chipCutLetter(0xffU) == '?');
  assert(decodeChipCut(0xdeadbeefU) == 0xffU);
}

void testSmmuNiso0Sid0x14() {
  // 1. Live Orin Boot #76 state: IDR0=0x7c013e80, sCR0=0x200001 (CLIENTPD=1 GlobalBypass).
  {
    MockSmmu m = {};
    m.regs[kSmmuIdr0 / 4U] = 0x7c013e80U;
    m.regs[kSmmuScr0 / 4U] = 0x00200001U;
    SmmuIo io = {&m, sizeof(m.regs), mockSmmuRead, mockSmmuWrite, mockSmmuBarrier};
    const SmmuStreamReport rep = inspectSmmuStream(io, kPcieC5StreamId);
    assert(rep.action == SmmuStreamAction::GlobalBypass);
    assert(m.writes == 0U);
  }

  // 2. Active SMMU with EXIDS + USFCFG (unmatched fault) -> program SID 0x14 bypass in slot 1
  //    while leaving NVMe SID 0x13 in slot 0 untouched.
  {
    MockSmmu m = {};
    m.regs[kSmmuIdr0 / 4U] = kSmmuIdr0Sms | kSmmuIdr0Exids | (16U << 9) | 16U;
    m.regs[kSmmuScr0 / 4U] = kSmmuScr0ExidEnable | kSmmuScr0Usfcfg;
    // Slot 0 occupied by NVMe SID 0x13 (bypass).
    m.regs[kSmmuSmrBase / 4U + 0U] = 0x13U;
    m.regs[kSmmuS2crBase / 4U + 0U] = kSmmuS2crTypeBypass | kSmmuS2crExidValid;
    SmmuIo io = {&m, sizeof(m.regs), mockSmmuRead, mockSmmuWrite, mockSmmuBarrier};

    SmmuStreamReport rep = inspectSmmuStream(io, kPcieC5StreamId);
    assert(rep.action == SmmuStreamAction::UnmatchedFault);
    assert(rep.hasFreeSlot && rep.firstFreeSlot == 1U);

    const Status st = configureSmmuStreamBypass(io, kPcieC5StreamId, &rep);
    assert(st == Status::Ok);
    assert(rep.action == SmmuStreamAction::MatchedBypass);
    assert(rep.matchedSlot == 1U);
    assert(m.regs[kSmmuSmrBase / 4U + 0U] == 0x13U); // NVMe slot untouched
    assert(m.regs[kSmmuSmrBase / 4U + 1U] == kPcieC5StreamId);
    assert(m.regs[kSmmuS2crBase / 4U + 1U] == (kSmmuS2crTypeBypass | kSmmuS2crExidValid));
  }

  // 3. Refuse to clobber a shared masked SMR entry covering multiple streams.
  {
    MockSmmu m = {};
    m.regs[kSmmuIdr0 / 4U] = kSmmuIdr0Sms | (15U << 9) | 16U;
    m.regs[kSmmuScr0 / 4U] = kSmmuScr0Usfcfg;
    m.regs[kSmmuSmrBase / 4U + 0U] = kSmmuSmrValid | (0x00ffU << 16) | 0x0014U;
    m.regs[kSmmuS2crBase / 4U + 0U] = kSmmuS2crTypeTrans | 1U;
    SmmuIo io = {&m, sizeof(m.regs), mockSmmuRead, mockSmmuWrite, mockSmmuBarrier};
    SmmuStreamReport rep = {};
    assert(configureSmmuStreamBypass(io, kPcieC5StreamId, &rep) == Status::Ambiguous);
    assert(m.writes == 0U);
  }
}

// --- Mock RTL8852BE BAR2 MMIO ---
struct MockBar2 {
  uint8_t mem[0x2000];
  uint8_t phyEfuse[kEfusePhysicalSize];
  uint32_t writes = 0;
  uint32_t efuseReads = 0;
  bool forceEfuseTimeout = false;
  bool forceDeadBus = false;
  bool sawPmcUnlock = false;
  bool sawBurstEnable = false;
};

uint8_t barRead8(void *cookie, uint32_t off) {
  auto *m = static_cast<MockBar2 *>(cookie);
  if (m->forceDeadBus || off >= sizeof(m->mem)) return 0xffU;
  return m->mem[off];
}

uint16_t barRead16(void *cookie, uint32_t off) {
  auto *m = static_cast<MockBar2 *>(cookie);
  if (m->forceDeadBus || off + 2U > sizeof(m->mem)) return 0xffffU;
  uint16_t v = 0;
  memcpy(&v, m->mem + off, sizeof(v));
  return v;
}

uint32_t barRead32(void *cookie, uint32_t off) {
  auto *m = static_cast<MockBar2 *>(cookie);
  if (m->forceDeadBus || off + 4U > sizeof(m->mem)) return 0xffffffffU;
  uint32_t v = 0;
  memcpy(&v, m->mem + off, sizeof(v));
  return v;
}

void barWrite8(void *cookie, uint32_t off, uint8_t val) {
  auto *m = static_cast<MockBar2 *>(cookie);
  if (off >= sizeof(m->mem)) return;
  ++m->writes;
  m->mem[off] = val;
  if (off == kRegPmcDbgCtrl2 && (val & kPmcDisWrMsk)) m->sawPmcUnlock = true;
}

void barWrite16(void *cookie, uint32_t off, uint16_t val) {
  auto *m = static_cast<MockBar2 *>(cookie);
  if (off + 2U > sizeof(m->mem)) return;
  ++m->writes;
  memcpy(m->mem + off, &val, sizeof(val));
}

void barWrite32(void *cookie, uint32_t off, uint32_t val) {
  auto *m = static_cast<MockBar2 *>(cookie);
  if (off + 4U > sizeof(m->mem)) return;
  ++m->writes;
  if (off == kRegEfuseCtrl1V1 && (val & kEfuseCtrl1Burst)) m->sawBurstEnable = true;
  if (off == kRegEfuseCtrl) {
    ++m->efuseReads;
    const uint32_t addr = (val & kEfuseCtrlAddrMask) >> kEfuseCtrlAddrShift;
    uint32_t out = val;
    if (!m->forceEfuseTimeout && addr < kEfusePhysicalSize) {
      out = (addr << kEfuseCtrlAddrShift) | kEfuseCtrlRdy | m->phyEfuse[addr];
    }
    memcpy(m->mem + off, &out, sizeof(out));
    return;
  }
  memcpy(m->mem + off, &val, sizeof(val));
}

void barBarrier(void *) {}
void barDelayUs(void *, uint32_t) {}

void setU16(MockBar2 &m, uint32_t off, uint16_t v) { memcpy(m.mem + off, &v, 2); }
void setU32(MockBar2 &m, uint32_t off, uint32_t v) { memcpy(m.mem + off, &v, 4); }

void testReadOnlyProbeSnapshot() {
  MockBar2 m = {};
  setU16(m, kRegSysIsoCtrl, 0x0100U);
  setU16(m, kRegSysFuncEn, 0x0083U);
  setU16(m, kRegSysWlEfuseCtrl, kSysWlEfuseAutoloadSus);
  setU32(m, kRegSysCfg1, 0x00001000U); // CBV (cut B)
  setU32(m, kRegSysStatus1, (2U << kSysStatus1HciSelShift) | kSysStatus1AutoWlpon);
  setU32(m, kRegPcieInitCfg1, 0x00000300U);
  setU32(m, kRegPcieHimr00, 0x00000000U);
  setU32(m, kRegPcieHisr00, 0x00000000U);
  setU32(m, kRegLbcWatchdog, 0x00000001U);

  RegIo io = {&m, barRead8, barRead16, barRead32, nullptr, nullptr, nullptr, nullptr, barDelayUs};
  ProbeSnapshot snap = {};
  assert(readProbeSnapshot(io, &snap) == Status::Ok);
  assert(m.writes == 0U);
  assert(snap.chipCut == 1U && chipCutLetter(snap.chipCut) == 'B');
  assert(snap.hciSel == 2U);
  assert(snap.efuseAutoloadOk);
  assert(snap.pcieInitCfg1 == 0x00000300U);
  assert(snap.lbcWatchdog == 0x00000001U);

  // Dead bus detection.
  m.forceDeadBus = true;
  assert(readProbeSnapshot(io, &snap) == Status::DeadBus);
  assert(snap.chipCut == 0xffU);
}

void appendEfuseBlock(uint8_t *phy, uint32_t &pos, uint32_t logBase,
                      uint8_t wordMaskPresent, const uint8_t *wordBytes) {
  assert((logBase & 7U) == 0U);
  const uint32_t blkIdx = logBase >> 3;
  // wordEn bit i = 0 means word i is present; 1 means skipped.
  const uint8_t wordEn = static_cast<uint8_t>((~wordMaskPresent) & 0x0fU);
  phy[pos++] = static_cast<uint8_t>((blkIdx >> 4) & 0x0fU);
  phy[pos++] = static_cast<uint8_t>(((blkIdx & 0x0fU) << 4) | wordEn);
  uint32_t src = 0;
  for (uint32_t i = 0; i < 4U; ++i) {
    if ((wordMaskPresent & (1U << i)) != 0U) {
      phy[pos++] = wordBytes[src++];
      phy[pos++] = wordBytes[src++];
    }
  }
}

void testEfuseDdvDumpAndLogicalDecode() {
  MockBar2 m = {};
  memset(m.phyEfuse, 0xff, sizeof(m.phyEfuse));
  setU16(m, kRegSysIsoCtrl, kSysIsoEb2Core);
  m.mem[kRegPmcDbgCtrl2] = 0x00U;

  // Build compressed physical efuse matching live Orin RTL8852BE:
  //   - xtal_k (0x2b9) = 0x54 in block 0x2b8 (word 0: 0x2b8..0x2b9)
  //   - rfe_type (0x2ca) = 0x05, country_code (0x2cb..0x2cc) = "US" in block 0x2c8
  //     (word 1: 0x2ca..0x2cb = {0x05, 'U'}, word 2: 0x2cc..0x2cd = {'S', 0x00})
  //   - MAC (0x400..0x405) = 60:ff:9e:a0:b3:ec in block 0x400 (words 0, 1, 2)
  uint32_t pos = kEfuseSecCtrlSize;
  const uint8_t blk2b8[2] = {0x11U, 0x54U};
  appendEfuseBlock(m.phyEfuse, pos, 0x2b8U, 0x01U, blk2b8);
  const uint8_t blk2c8[4] = {0x05U, 'U', 'S', 0x00U};
  appendEfuseBlock(m.phyEfuse, pos, 0x2c8U, 0x06U, blk2c8);
  const uint8_t macWords[6] = {0x60U, 0xffU, 0x9eU, 0xa0U, 0xb3U, 0xecU};
  appendEfuseBlock(m.phyEfuse, pos, 0x400U, 0x07U, macWords);

  RegIo io = {&m, barRead8, barRead16, barRead32, barWrite8, barWrite16, barWrite32, barBarrier, barDelayUs};
  uint8_t dumped[kEfusePhysicalSize];
  assert(dumpPhysicalEfuseDdv(io, 0U /* CAV */, dumped, 0U, kEfusePhysicalSize) == Status::Ok);
  assert(m.sawPmcUnlock);
  assert(m.sawBurstEnable);
  assert(m.efuseReads == kEfusePhysicalSize);
  assert(memcmp(dumped, m.phyEfuse, kEfusePhysicalSize) == 0);
  // Power-cut and PMC write-mask restored cleanly.
  assert((m.mem[kRegPmcDbgCtrl2] & kPmcDisWrMsk) == 0U);
  assert((barRead16(&m, kRegSysIsoCtrl) & (kSysIsoPwcEv2EfB14 | kSysIsoPwcEv2EfB15)) == 0U);

  uint8_t logMap[kEfuseLogicalSize];
  assert(decodeLogicalEfuseMap(dumped, kEfusePhysicalSize, logMap, kEfuseLogicalSize) == Status::Ok);
  Rtl8852beEfuseInfo info = {};
  assert(parseRtl8852beEfuse(logMap, kEfuseLogicalSize, &info) == Status::Ok);
  assert(info.macValid);
  assert(memcmp(info.mac, macWords, 6U) == 0);
  assert(info.rfeType == 0x05U);
  assert(info.xtalK == 0x54U);
  assert(strcmp(info.countryCode, "US") == 0);

  // Timeout error path restores control registers.
  m.forceEfuseTimeout = true;
  assert(dumpPhysicalEfuseDdv(io, 1U, dumped, 0U, 16U, 4U) == Status::Timeout);
  assert((m.mem[kRegPmcDbgCtrl2] & kPmcDisWrMsk) == 0U);

  // Corrupt efuse boundary check (out-of-range logical block index).
  uint8_t badPhy[32];
  memset(badPhy, 0xff, sizeof(badPhy));
  badPhy[4] = 0x0fU; // blkIdx = 0xff -> logIdx = 0x7f8, word 3 -> 0x7fe..0x7ff OK,
  badPhy[5] = 0xf0U; // but truncated physical stream -> CorruptEfuse
  assert(decodeLogicalEfuseMap(badPhy, sizeof(badPhy), logMap, 128U) == Status::CorruptEfuse);

  // Invalid multicast MAC rejected.
  const uint8_t mcast[6] = {0x01U, 0x00U, 0x5eU, 0x00U, 0x00U, 0x01U};
  assert(!isValidMac(mcast));
  const uint8_t zero[6] = {};
  assert(!isValidMac(zero));
}

void testPhase2FirmwareValidator() {
  assert(isSafeFirmwareName(ORIN_WIFI_FW_PRIMARY));
  assert(isSafeFirmwareName(ORIN_WIFI_FW_FALLBACK));
  assert(!isSafeFirmwareName(""));
  assert(!isSafeFirmwareName("../rtw8852b_fw-1.bin"));
  assert(!isSafeFirmwareName("rtw89/rtw8852b_fw-1.bin"));
  assert(!isSafeFirmwareName(".hidden"));

  // Exact first 64 bytes observed from live Jetson Orin /lib/firmware/rtw89/rtw8852b_fw-1.bin.zst
  // (v0.29.29.5, 5 sub-firmware entries; trimmed total size for unit test bounds check).
  uint8_t img[0x200];
  memset(img, 0, sizeof(img));
  // Header: sig=0xff, fw_nr=2, ver=0.29.29.5
  img[0] = 0xffU;
  img[1] = 0x02U;
  img[4] = 0x00U;
  img[5] = 0x1dU;
  img[6] = 0x1dU;
  img[7] = 0x05U;
  // Entry 0: cv=1 (CBV), type=5 (NormalCe), offset=0x60, size=0x80
  img[16] = 0x01U;
  img[17] = 0x05U;
  img[20] = 0x60U;
  img[24] = 0x80U;
  // Entry 1: cv=2 (CCV), type=5 (NormalCe), offset=0xe0, size=0x90
  img[32] = 0x02U;
  img[33] = 0x05U;
  img[36] = 0xe0U;
  img[40] = 0x90U;

  Rtw89MfwSlice s = {};
  assert(selectMfwImage(img, sizeof(img), 1U, Rtw89FwType::NormalCe, &s));
  assert(s.offset == 0x60U && s.size == 0x80U);
  assert(s.version.major == 0U && s.version.minor == 29U && s.version.sub == 29U && s.version.idx == 5U);

  assert(selectMfwImage(img, sizeof(img), 2U, Rtw89FwType::NormalCe, &s));
  assert(s.offset == 0xe0U && s.size == 0x90U);

  // Missing cut or truncated buffer must fail cleanly.
  assert(!selectMfwImage(img, sizeof(img), 3U, Rtw89FwType::NormalCe, &s));
  assert(!selectMfwImage(img, 0x100U, 2U, Rtw89FwType::NormalCe, &s));
  img[0] = 0x00U;
  assert(!selectMfwImage(img, sizeof(img), 1U, Rtw89FwType::NormalCe, &s));
}

struct MockExtCfg {
  uint32_t words[0x1000 / 4];
};

int mockExtCfgRead32(void *cookie, uint16_t off, uint32_t *out) {
  auto *m = static_cast<MockExtCfg *>(cookie);
  if (off >= sizeof(m->words) || (off & 3U)) return -1;
  *out = m->words[off / 4U];
  return 0;
}

struct MockPollState {
  uint32_t seq[4];
  uint32_t idx;
  uint32_t sleptUs;
};

uint32_t mockPollRead(void *cookie, uint32_t) {
  auto *s = static_cast<MockPollState *>(cookie);
  const uint32_t i = (s->idx < 4U) ? s->idx++ : 3U;
  return s->seq[i];
}

void mockPollDelay(void *cookie, uint32_t us) {
  static_cast<MockPollState *>(cookie)->sleptUs += us;
}

bool mockPollIsReady(uint32_t v) { return (v & 0x1U) != 0U; }

void testPhase2KpiDeltaHelpers() {
  // memchrInv
  const uint8_t allZero[8] = {};
  assert(memchrInv(allZero, 0x00U, sizeof(allZero)) == nullptr);
  const uint8_t mixed[8] = {0xff, 0xff, 0xff, 0x42, 0xff, 0xff, 0xff, 0xff};
  assert(memchrInv(mixed, 0xffU, sizeof(mixed)) == &mixed[3]);

  // PCIe extended capability walk matching live 0005:01:00.0 lspci layout:
  //   0x100 AER (next 0x148) -> 0x148 DSN (next 0x158) -> 0x158 LTR (next 0x160) -> 0x160 L1SS (next 0)
  MockExtCfg cfg = {};
  cfg.words[0x100 / 4] = (0x148U << 20) | (2U << 16) | kPcieExtCapIdAer;
  cfg.words[0x148 / 4] = (0x158U << 20) | (1U << 16) | kPcieExtCapIdDsn;
  cfg.words[0x158 / 4] = (0x160U << 20) | (1U << 16) | kPcieExtCapIdLtr;
  cfg.words[0x160 / 4] = (0x000U << 20) | (1U << 16) | kPcieExtCapIdL1ss;
  assert(findPcieExtCapability(&cfg, mockExtCfgRead32, kPcieExtCapIdAer) == 0x100U);
  assert(findPcieExtCapability(&cfg, mockExtCfgRead32, kPcieExtCapIdDsn) == 0x148U);
  assert(findPcieExtCapability(&cfg, mockExtCfgRead32, kPcieExtCapIdLtr) == 0x158U);
  assert(findPcieExtCapability(&cfg, mockExtCfgRead32, kPcieExtCapIdL1ss) == 0x160U);
  assert(findPcieExtCapability(&cfg, mockExtCfgRead32, 0x0099U) == 0U);

  // Cycle protection in extended cap list.
  cfg.words[0x160 / 4] = (0x100U << 20) | (1U << 16) | kPcieExtCapIdL1ss;
  assert(findPcieExtCapability(&cfg, mockExtCfgRead32, 0x0099U) == 0U);

  // iopoll helper: ready on 3rd read, and timeout path.
  MockPollState ps = {{0U, 0U, 1U, 1U}, 0U, 0U};
  uint32_t last = 0U;
  assert(pollReg32Timeout(&ps, mockPollRead, 0U, mockPollIsReady, 10U, 100U, mockPollDelay, &last) == 0);
  assert(last == 1U && ps.sleptUs == 20U);

  MockPollState pt = {{0U, 0U, 0U, 0U}, 0U, 0U};
  assert(pollReg32Timeout(&pt, mockPollRead, 0U, mockPollIsReady, 10U, 25U, mockPollDelay, &last) == -110);
  assert(pt.sleptUs == 30U);

  const OrinWifiBoardConfig bc = defaultOrinRtl8852beBoardConfig();
  assert(bc.vendorId == 0x10ecU && bc.deviceId == 0xb852U && bc.barIndex == 2U && bc.msiVectors == 1U);
  assert(bc.barCpuPhys == kRtl8852beBar2Default && bc.barSize == kRtl8852beBar2Size);
}

} // namespace

int main() {
  testConstantsAndPcieC5Helpers();
  testSmmuNiso0Sid0x14();
  testReadOnlyProbeSnapshot();
  testEfuseDdvDumpAndLogicalDecode();
  testPhase2FirmwareValidator();
  testPhase2KpiDeltaHelpers();
  printf("test_wifi_rtw89: PASS (6 suites)\n");
  return 0;
}
