// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for OrinRtl8125.h (SMMU-500 bypass, register contract,
// initHardware sequence, MAC fallback, PHY decode, TX/RX ring & wrap math).

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../package/OrinRtl8125.h"

using namespace orin_rtl8125;

namespace {

struct FakeSmmu {
  uint32_t regs[0x4000 / 4];
  uint32_t opsCount;
  struct Op {
    bool isBarrier;
    size_t off;
    uint32_t val;
  } ops[32];
  bool corruptReadback;
  size_t corruptOff;

  FakeSmmu() {
    memset(regs, 0, sizeof(regs));
    opsCount = 0;
    memset(ops, 0, sizeof(ops));
    corruptReadback = false;
    corruptOff = 0;
  }

  static int read32(void *c, size_t off, uint32_t *out) {
    auto *s = static_cast<FakeSmmu *>(c);
    if (off + 4 > sizeof(s->regs) || (off & 3)) return -1;
    uint32_t v = s->regs[off / 4];
    if (s->corruptReadback && off == s->corruptOff) v ^= 0x10000U;
    *out = v;
    return 0;
  }
  static int write32(void *c, size_t off, uint32_t val) {
    auto *s = static_cast<FakeSmmu *>(c);
    if (off + 4 > sizeof(s->regs) || (off & 3)) return -1;
    s->regs[off / 4] = val;
    if (s->opsCount < 32) s->ops[s->opsCount++] = {false, off, val};
    return 0;
  }
  static int barrier(void *c) {
    auto *s = static_cast<FakeSmmu *>(c);
    if (s->opsCount < 32) s->ops[s->opsCount++] = {true, 0, 0};
    return 0;
  }
  SmmuIo io() { return {this, sizeof(regs), read32, write32, barrier}; }
};

struct FakeNic {
  uint8_t mmio[0x10000];
  uint16_t ocp[0x10000];
  bool touched0xEC;
  bool sawEb58Clear;
  bool sawHighBeforeLowTx;
  bool sawHighBeforeLowRx;
  bool sawImrZero;
  bool sawIsrAck;
  uint32_t writeCount;
  uint32_t txHiOrder;
  uint32_t txLoOrder;
  uint32_t rxHiOrder;
  uint32_t rxLoOrder;
  uint32_t intMitiZeroed;
  uint32_t lastTppoll;
  uint32_t tppollWrites;

  FakeNic() {
    memset(mmio, 0, sizeof(mmio));
    memset(ocp, 0, sizeof(ocp));
    touched0xEC = false;
    sawEb58Clear = false;
    sawHighBeforeLowTx = false;
    sawHighBeforeLowRx = false;
    sawImrZero = false;
    sawIsrAck = false;
    writeCount = 0;
    txHiOrder = txLoOrder = rxHiOrder = rxLoOrder = 0;
    intMitiZeroed = 0;
    lastTppoll = 0;
    tppollWrites = 0;
    // Start with new TX desc format bit set so we verify initHardware clears it.
    ocp[0xeb58U / 2U] = 0x0001U;
    // Start with RxDescV4 bit set and RXDV gate set so we verify initHardware clears both.
    mmio[kRegRxDescV4Ctrl] = kRxDescV4Enable0;
    writeRaw32(kRegMisc, kMiscRxdvGatedEn);
    writeRaw8(kRegMcuCmd, kMcuRxTxEmpty);
    writeRaw16(kRegIntrMitigate, kIntrMitRxTxEmptyMask);
    writeRaw32(kRegTxConfig, 0x64100000U);
  }

  void writeRaw8(uint32_t off, uint8_t v) { mmio[off] = v; }
  void writeRaw16(uint32_t off, uint16_t v) { memcpy(mmio + off, &v, 2); }
  void writeRaw32(uint32_t off, uint32_t v) { memcpy(mmio + off, &v, 4); }

  static uint8_t read8(void *c, uint32_t off) {
    return static_cast<FakeNic *>(c)->mmio[off];
  }
  static uint16_t read16(void *c, uint32_t off) {
    uint16_t v = 0;
    memcpy(&v, static_cast<FakeNic *>(c)->mmio + off, 2);
    return v;
  }
  static uint32_t read32(void *c, uint32_t off) {
    uint32_t v = 0;
    memcpy(&v, static_cast<FakeNic *>(c)->mmio + off, 4);
    return v;
  }
  static void write8(void *c, uint32_t off, uint8_t v) {
    auto *n = static_cast<FakeNic *>(c);
    ++n->writeCount;
    if (off >= 0xecU && off < 0xf0U) n->touched0xEC = true;
    if (off == kRegChipCmd && (v & kCmdReset)) {
      n->mmio[off] = static_cast<uint8_t>(v & ~kCmdReset);
      return;
    }
    n->mmio[off] = v;
  }
  static void write16(void *c, uint32_t off, uint16_t v) {
    auto *n = static_cast<FakeNic *>(c);
    ++n->writeCount;
    if (off >= 0xecU && off < 0xf0U) n->touched0xEC = true;
    if (off == kRegTpPoll) {
      n->lastTppoll = v;
      ++n->tppollWrites;
    }
    memcpy(n->mmio + off, &v, 2);
  }
  static void write32(void *c, uint32_t off, uint32_t v) {
    auto *n = static_cast<FakeNic *>(c);
    ++n->writeCount;
    if (off >= 0xecU && off < 0xf0U) n->touched0xEC = true;
    if (off == kRegImr0 && v == 0U) n->sawImrZero = true;
    if (off == kRegIsr0 && v == 0xffffffffU) n->sawIsrAck = true;
    if (off >= kRegIntMitiBase && off < kRegIntMitiEnd && v == 0U) ++n->intMitiZeroed;
    if (off == kRegTnpdsHigh) n->txHiOrder = n->writeCount;
    if (off == kRegTnpdsLow) {
      n->txLoOrder = n->writeCount;
      if (n->txHiOrder && n->txHiOrder < n->txLoOrder) n->sawHighBeforeLowTx = true;
    }
    if (off == kRegRdsarHigh) n->rxHiOrder = n->writeCount;
    if (off == kRegRdsarLow) {
      n->rxLoOrder = n->writeCount;
      if (n->rxHiOrder && n->rxHiOrder < n->rxLoOrder) n->sawHighBeforeLowRx = true;
    }
    if (off == kRegMacOcp) {
      const uint32_t reg = (v >> 15) & 0xffffU;
      if (v & kOcpFlagWrite) {
        const uint16_t data = static_cast<uint16_t>(v & 0xffffU);
        n->ocp[reg / 2U] = data;
        if (reg == 0xeb58U && (data & 0x0001U) == 0U) n->sawEb58Clear = true;
        memcpy(n->mmio + off, &v, 4);
      } else {
        const uint32_t out = n->ocp[reg / 2U];
        memcpy(n->mmio + off, &out, 4);
      }
      return;
    }
    memcpy(n->mmio + off, &v, 4);
  }
  static void barrier(void *) {}
  static void delayUs(void *, uint32_t) {}
  RegIo io() { return {this, read8, read16, read32, write8, write16, write32, barrier, delayUs}; }
};

void testSmmuBypass() {
  // GlobalBypass: no writes.
  {
    FakeSmmu s;
    s.regs[kSmmuIdr0 / 4] = kSmmuIdr0Sms | 8U;
    s.regs[kSmmuScr0 / 4] = kSmmuScr0ClientPd;
    SmmuStreamReport rep = {};
    assert(configureSmmuStreamBypass(s.io(), kPcieC1StreamId, &rep) == Status::Ok);
    assert(rep.action == SmmuStreamAction::GlobalBypass);
    assert(s.opsCount == 0U);
  }

  // UnmatchedBypass (USFCFG=0): no writes.
  {
    FakeSmmu s;
    s.regs[kSmmuIdr0 / 4] = kSmmuIdr0Sms | (0xfU << 9) | 8U;
    s.regs[kSmmuScr0 / 4] = 0U;
    SmmuStreamReport rep = {};
    assert(configureSmmuStreamBypass(s.io(), kPcieC1StreamId, &rep) == Status::Ok);
    assert(rep.action == SmmuStreamAction::UnmatchedBypass);
    assert(s.opsCount == 0U);
  }

  // Non-EXIDS NeedsTranslation -> MatchedBypass.
  {
    FakeSmmu s;
    s.regs[kSmmuIdr0 / 4] = kSmmuIdr0Sms | (0xfU << 9) | 8U;
    s.regs[kSmmuScr0 / 4] = kSmmuScr0Usfcfg;
    s.regs[(kSmmuSmrBase + 2 * 4) / 4] = kSmmuSmrValid | kPcieC1StreamId;
    s.regs[(kSmmuS2crBase + 2 * 4) / 4] = kSmmuS2crTypeTrans | 3U;
    SmmuStreamReport rep = {};
    assert(configureSmmuStreamBypass(s.io(), kPcieC1StreamId, &rep) == Status::Ok);
    assert(rep.action == SmmuStreamAction::MatchedBypass);
    assert(rep.matchedSlot == 2U);
    assert(s.regs[(kSmmuSmrBase + 2 * 4) / 4] == (kSmmuSmrValid | kPcieC1StreamId));
    assert(s.regs[(kSmmuS2crBase + 2 * 4) / 4] == kSmmuS2crTypeBypass);
    assert(s.opsCount == 4U);
    assert(!s.ops[0].isBarrier && s.ops[0].off == kSmmuS2crBase + 8 && s.ops[0].val == kSmmuS2crTypeBypass);
    assert(s.ops[1].isBarrier);
    assert(!s.ops[2].isBarrier && s.ops[2].off == kSmmuSmrBase + 8 && s.ops[2].val == (kSmmuSmrValid | kPcieC1StreamId));
    assert(s.ops[3].isBarrier);
  }

  // EXIDS UnmatchedFault -> exact EXIDVALID sequencing.
  {
    FakeSmmu s;
    s.regs[kSmmuIdr0 / 4] = kSmmuIdr0Sms | kSmmuIdr0Exids | 4U;
    s.regs[kSmmuScr0 / 4] = kSmmuScr0ExidEnable | kSmmuScr0Usfcfg;
    // Occupy slot 0 with another stream.
    s.regs[(kSmmuSmrBase + 0) / 4] = 0x13U;
    s.regs[(kSmmuS2crBase + 0) / 4] = kSmmuS2crExidValid | kSmmuS2crTypeBypass;
    SmmuStreamReport rep = {};
    assert(configureSmmuStreamBypass(s.io(), kPcieC1StreamId, &rep) == Status::Ok);
    assert(rep.action == SmmuStreamAction::MatchedBypass);
    assert(rep.matchedSlot == 1U);
    assert(s.opsCount == 6U);
    assert(!s.ops[0].isBarrier && s.ops[0].off == kSmmuS2crBase + 4 && s.ops[0].val == kSmmuS2crTypeBypass);
    assert(s.ops[1].isBarrier);
    assert(!s.ops[2].isBarrier && s.ops[2].off == kSmmuSmrBase + 4 && s.ops[2].val == kPcieC1StreamId);
    assert(s.ops[3].isBarrier);
    assert(!s.ops[4].isBarrier && s.ops[4].off == kSmmuS2crBase + 4 && s.ops[4].val == (kSmmuS2crTypeBypass | kSmmuS2crExidValid));
    assert(s.ops[5].isBarrier);
  }

  // Shared masked SMR refusal.
  {
    FakeSmmu s;
    s.regs[kSmmuIdr0 / 4] = kSmmuIdr0Sms | (0xfU << 9) | 4U;
    s.regs[kSmmuScr0 / 4] = kSmmuScr0Usfcfg;
    s.regs[kSmmuSmrBase / 4] = kSmmuSmrValid | (0x01U << 16) | 0x04U;
    s.regs[kSmmuS2crBase / 4] = kSmmuS2crTypeTrans;
    SmmuStreamReport rep = {};
    assert(configureSmmuStreamBypass(s.io(), kPcieC1StreamId, &rep) == Status::Ambiguous);
    assert(s.opsCount == 0U);
  }

  // Pending GFSR refusal.
  {
    FakeSmmu s;
    s.regs[kSmmuIdr0 / 4] = kSmmuIdr0Sms | (0xfU << 9) | 4U;
    s.regs[kSmmuScr0 / 4] = kSmmuScr0Usfcfg;
    s.regs[kSmmuGfsr / 4] = 0x2U;
    SmmuStreamReport rep = {};
    assert(configureSmmuStreamBypass(s.io(), kPcieC1StreamId, &rep) == Status::Unsupported);
    assert(rep.action == SmmuStreamAction::FaultPending);
  }

  // Readback mismatch fails hard.
  {
    FakeSmmu s;
    s.regs[kSmmuIdr0 / 4] = kSmmuIdr0Sms | (0xfU << 9) | 4U;
    s.regs[kSmmuScr0 / 4] = kSmmuScr0Usfcfg;
    s.corruptReadback = true;
    s.corruptOff = kSmmuS2crBase;
    SmmuStreamReport rep = {};
    assert(configureSmmuStreamBypass(s.io(), kPcieC1StreamId, &rep) == Status::IoError);
  }
}

void testRegisterContractAndInit() {
  assert(sizeof(Desc) == 16U);
  assert(kRegImr0 == 0x38U);
  assert(kRegIsr0 == 0x3cU);
  assert(kRegTpPoll == 0x90U);
  assert(kRegChipCmd == 0x37U);
  assert(kRegCfg9346 == 0x50U);
  assert(kRegTxConfig == 0x40U);
  assert(kRegRxConfig == 0x44U);
  assert(kRegRxMaxSize == 0xdaU);
  assert(kRegTnpdsLow == 0x20U);
  assert(kRegRdsarLow == 0xe4U);
  assert(kRegMisc == 0xf0U);
  assert(kRegMac0Backup == 0x19e0U);
  assert(isRtl8125Xid(0x64100000U));
  assert(isRtl8125Xid(0x60900000U));
  assert(!isRtl8125Xid(0xffffffffU));
  assert(!isRtl8125Xid(0x54000000U));
  assert(pcieC1ApplReady(kPcieApplPinmuxPexRst, kPcieApplCtrlLtssmEn));
  assert(!pcieC1ApplReady(0U, kPcieApplCtrlLtssmEn));
  assert(isValidBar2Base(kRtl8125Bar2Default));
  assert(!isValidBar2Base(0x10000ULL));
  assert(kPcieC1EcamBus1Base == 0x20b0100000ULL);
  assert(kPcieC1EcamBus1Size == 0x1000ULL);

  FakeNic nic;
  const uint8_t mac[6] = {0x44, 0x9a, 0x8a, 0xd7, 0x47, 0x2b};
  assert(initHardware(nic.io(), 0x12345678900ULL, 0x12345678a00ULL, mac, false, true) == Status::Ok);
  assert(nic.sawImrZero);
  assert(nic.sawIsrAck);
  assert(nic.sawEb58Clear);
  assert((nic.ocp[0xeb58U / 2U] & 0x0001U) == 0U);
  assert(nic.sawHighBeforeLowTx);
  assert(nic.sawHighBeforeLowRx);
  assert(nic.intMitiZeroed == (kRegIntMitiEnd - kRegIntMitiBase) / 4U);
  assert(!nic.touched0xEC);
  assert(nic.mmio[kRegChipCmd] == (kCmdTxEnb | kCmdRxEnb));
  assert(nic.mmio[kRegCfg9346] == kCfg9346Lock);
  assert((nic.mmio[kRegRxDescV4Ctrl] & kRxDescV4Enable0) == 0U);
  assert((FakeNic::read32(&nic, kRegMisc) & kMiscRxdvGatedEn) == 0U);
  assert(FakeNic::read32(&nic, kRegImr0) == 0U);
  assert(FakeNic::read32(&nic, kRegTnpdsLow) == 0x45678900U);
  assert(FakeNic::read32(&nic, kRegTnpdsHigh) == 0x00000123U);
  assert(FakeNic::read32(&nic, kRegRdsarLow) == 0x45678a00U);
  assert(FakeNic::read32(&nic, kRegRdsarHigh) == 0x00000123U);
  assert(FakeNic::read16(&nic, kRegRxMaxSize) == kRxMaxSizeReg);
  assert(FakeNic::read32(&nic, kRegTxConfig) == kTcrDefault8125);
  assert(FakeNic::read32(&nic, kRegRxConfig) ==
         (kRcrFetchDflt8125 | kRcrDmaBurstUnlimited | kRcrPauseSlotOn |
          kRcrAcceptMyPhys | kRcrAcceptBroadcast | kRcrAcceptMulticast));
  assert(memcmp(nic.mmio + kRegMac0, mac, 6) == 0);
  // Reject unaligned ring base.
  assert(initHardware(nic.io(), 0x10080ULL, 0x10100ULL, mac, false, true) == Status::InvalidAddress);
}

void testMacFallbackAndPhy() {
  const uint8_t liveMac[6] = {0x44, 0x9a, 0x8a, 0xd7, 0x47, 0x2b};
  const uint8_t mac0Alt[6] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60};
  const uint8_t fallback[6] = {0x02, 0x54, 0x32, 0xab, 0xcd, 0xef};
  uint8_t out[6] = {};
  bool usedFallback = false;

  // Prefer MAC0_BKP.
  FakeNic nic;
  memcpy(nic.mmio + kRegMac0Backup, liveMac, 6);
  memcpy(nic.mmio + kRegMac0, mac0Alt, 6);
  assert(readMacAddress(nic.io(), out, fallback, &usedFallback));
  assert(!usedFallback && memcmp(out, liveMac, 6) == 0);

  // Fall back to MAC0 when MAC0_BKP is multicast/all-FF.
  memset(nic.mmio + kRegMac0Backup, 0xff, 6);
  assert(readMacAddress(nic.io(), out, fallback, &usedFallback));
  assert(!usedFallback && memcmp(out, mac0Alt, 6) == 0);

  // Fall back to derived MAC when both are invalid (zero / multicast).
  memset(nic.mmio + kRegMac0Backup, 0x00, 6);
  nic.mmio[kRegMac0] = 0x01; // multicast bit
  assert(readMacAddress(nic.io(), out, fallback, &usedFallback));
  assert(usedFallback && memcmp(out, fallback, 6) == 0);

  // PHY status decode.
  bool up = false, fd = false;
  uint64_t bps = 0;
  decodePhyLinkStatus(kPhyLinkStatus | kPhy2500MbpsF, &up, &bps, &fd);
  assert(up && fd && bps == 2500000000ULL);
  decodePhyLinkStatus(kPhyLinkStatus | kPhy1000MbpsF, &up, &bps, &fd);
  assert(up && fd && bps == 1000000000ULL);
  decodePhyLinkStatus(kPhyLinkStatus | kPhy100Mbps | kPhyFullDup, &up, &bps, &fd);
  assert(up && fd && bps == 100000000ULL);
  decodePhyLinkStatus(kPhyLinkStatus | kPhy10Mbps, &up, &bps, &fd);
  assert(up && !fd && bps == 10000000ULL);
  decodePhyLinkStatus(0x0000U, &up, &bps, &fd);
  assert(!up && bps == 0ULL);
  decodePhyLinkStatus(0xffffU, &up, &bps, &fd);
  assert(!up && bps == 0ULL);
}

void testRingsAndWrap() {
  Desc tx[kTxDescCount];
  Desc rx[kRxDescCount];
  RingState r = {};
  assert(initRingState(&r, 3U, kRxDescCount) == Status::BadArgument);
  assert(initRingState(&r, kTxDescCount, kRxDescCount) == Status::Ok);
  initTxRing(tx, kTxDescCount);
  initRxRing(rx, kRxDescCount, 0x200000000ULL, kBufferStride, kBufferStride);

  assert(tx[kTxDescCount - 1U].opts1 == kDescRingEnd);
  assert(rx[0].opts1 == (kDescOwn | kBufferStride));
  assert(rx[0].addr == 0x200000000ULL);
  assert(rx[kRxDescCount - 1U].opts1 == (kDescOwn | kDescRingEnd | kBufferStride));

  // Reject zero / oversized frames.
  uint32_t slot = 0, wire = 0;
  assert(prepareTxDesc(tx, r, 0x100000ULL, 0U, &slot, &wire) == Status::BadArgument);
  assert(prepareTxDesc(tx, r, 0x100000ULL, kEthMaxWireNoFcs + 1U, &slot, &wire) == Status::FrameTooLarge);

  // Fill entire TX ring; verify short frame padded to 60B and RingEnd preserved.
  for (uint32_t i = 0; i < kTxDescCount; ++i) {
    const uint32_t len = (i == 0U) ? 42U : 128U;
    assert(prepareTxDesc(tx, r, 0x100000000ULL + i * kBufferStride, len, &slot, &wire) == Status::Ok);
    assert(slot == i);
    assert(wire == ((i == 0U) ? kEthMinFrameBytes : 128U));
    assert((tx[slot].opts1 & kDescOwn) == 0U);
    commitTxDesc(tx, r, slot);
    assert((tx[slot].opts1 & (kDescOwn | kDescFirstFrag | kDescLastFrag)) ==
           (kDescOwn | kDescFirstFrag | kDescLastFrag));
  }
  assert((tx[kTxDescCount - 1U].opts1 & kDescRingEnd) != 0U);
  assert(txSlotsAvailable(r) == 0U);
  assert(prepareTxDesc(tx, r, 0x100000ULL, 64U, &slot, &wire) == Status::RingFull);

  // Complete first 10 descriptors; verify reclaim + extra doorbell hint.
  for (uint32_t i = 0; i < 10U; ++i) tx[i].opts1 &= ~kDescOwn;
  const uint32_t rec = reclaimTxDescs(tx, r);
  assert(rec == 10U);
  assert(txSlotsAvailable(r) == 10U);
  assert(shouldKickTxDoorbell(rec, r));

  // Complete remaining 54 descriptors.
  for (uint32_t i = 10U; i < kTxDescCount; ++i) tx[i].opts1 &= ~kDescOwn;
  assert(reclaimTxDescs(tx, r) == kTxDescCount - 10U);
  assert(txSlotsAvailable(r) == kTxDescCount);
  assert((tx[kTxDescCount - 1U].opts1 & kDescRingEnd) != 0U);
  assert(!shouldKickTxDoorbell(54U, r));

  // Explicit UINT32_MAX -> 0 monotonic wrap test.
  r.txCur = UINT32_MAX - 2U;
  r.txDirty = UINT32_MAX - 2U;
  for (uint32_t i = 0; i < 8U; ++i) {
    assert(prepareTxDesc(tx, r, 0x300000000ULL + i * kBufferStride, 64U, &slot, &wire) == Status::Ok);
    commitTxDesc(tx, r, slot);
  }
  assert(txSlotsAvailable(r) == kTxDescCount - 8U);
  for (uint32_t i = 0; i < 8U; ++i) {
    const uint32_t s = (UINT32_MAX - 2U + i) & (kTxDescCount - 1U);
    tx[s].opts1 &= ~kDescOwn;
  }
  assert(reclaimTxDescs(tx, r) == 8U);
  assert(txSlotsAvailable(r) == kTxDescCount);

  // RX descriptor state machine.
  uint32_t frameLen = 0;
  bool err = false;
  assert(!rxFrameInfo(rx[0], kBufferStride, &frameLen, &err)); // NIC owned

  // Good 100-byte wire frame (96B excluding 4B FCS).
  rx[0].opts1 = kDescFirstFrag | kDescLastFrag | 100U;
  assert(rxFrameInfo(rx[0], kBufferStride, &frameLen, &err));
  assert(!err && frameLen == 96U);

  // Hardware error summary.
  rx[1].opts1 = kDescFirstFrag | kDescLastFrag | kRxDescRes | 100U;
  assert(rxFrameInfo(rx[1], kBufferStride, &frameLen, &err) && err);

  // Fragmented frame rejected.
  rx[2].opts1 = kDescFirstFrag | 100U;
  assert(rxFrameInfo(rx[2], kBufferStride, &frameLen, &err) && err);

  // Runt (< 18 bytes incl FCS) and oversized rejected.
  rx[3].opts1 = kDescFirstFrag | kDescLastFrag | 17U;
  assert(rxFrameInfo(rx[3], kBufferStride, &frameLen, &err) && err);
  rx[4].opts1 = kDescFirstFrag | kDescLastFrag | (kBufferStride + 1U);
  assert(rxFrameInfo(rx[4], kBufferStride, &frameLen, &err) && err);

  // Recycle last descriptor preserves RingEnd and sets DescOwn.
  recycleRxDesc(rx[kRxDescCount - 1U], true, 0x20007f800ULL, kBufferStride);
  assert(rx[kRxDescCount - 1U].addr == 0x20007f800ULL);
  assert(rx[kRxDescCount - 1U].opts1 == (kDescOwn | kDescRingEnd | kBufferStride));
}

} // namespace

int main() {
  testSmmuBypass();
  testRegisterContractAndInit();
  testMacFallbackAndPhy();
  testRingsAndWrap();
  printf("test_rtl8125: ALL PASS (smmu, regs/init, mac/phy, rings/wrap)\n");
  return 0;
}
