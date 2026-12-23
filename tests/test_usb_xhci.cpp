// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for OrinUsbXhci.h (compile with -std=c++17 -Wall -Wextra -Werror).

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../package/OrinUsbXhci.h"

using namespace orin_usb;

namespace {

struct MockMmio {
  uint32_t words[0x1000 / 4] = {};
  uint32_t reads = 0;
  uint32_t writes = 0;
  bool failIo = false;
  bool forbidWrites = false;
  uint32_t collideSlot = 0xffffffffU;
  uint32_t collideCount = 0;
  uint32_t lastCsbPage = 0xffffffffU;
  uint32_t csbValue = 0;
  bool autoClearOwner = false;

  MmioIo io(size_t bytes = sizeof(words)) {
    MmioIo m = {};
    m.cookie = this;
    m.registerBytes = bytes;
    m.read32 = read32;
    m.write32 = write32;
    m.barrier = barrier;
    return m;
  }

  static int read32(void *cookie, size_t offset, uint32_t *out) {
    auto *self = static_cast<MockMmio *>(cookie);
    if (self->failIo || offset > sizeof(self->words) - 4U || (offset & 3U)) return -1;
    ++self->reads;
    *out = self->words[offset / 4U];
    return 0;
  }

  static int write32(void *cookie, size_t offset, uint32_t value) {
    auto *self = static_cast<MockMmio *>(cookie);
    assert(!self->forbidWrites);
    if (self->failIo || offset > sizeof(self->words) - 4U || (offset & 3U)) return -1;
    ++self->writes;
    self->words[offset / 4U] = value;
    if (self->autoClearOwner && offset == kBar2AruMboxCmd && (value & kMboxDestFalc)) {
      self->words[kBar2AruMboxOwner / 4U] = kMboxOwnerNone;
    }
    if (self->collideCount > 0 && offset == kSmmuSmrBase + size_t(self->collideSlot) * 4U) {
      --self->collideCount;
      // Simulate concurrent RTL8125 SID 0x05 claiming the same free SMR slot.
      self->words[offset / 4U] = kSmmuSmrValid | 0x05U;
    }
    return 0;
  }

  static int barrier(void *) { return 0; }
};

struct Bar2CsbMock {
  uint32_t c11Range = 0;
  uint32_t csbPage0[0x200 / 4] = {};
  uint32_t csbPageX[0x200 / 4] = {};
  uint32_t targetPageX = 0x101a00U >> kCsbPageSelectShift;
  uint32_t writes = 0;

  MmioIo io() {
    MmioIo m = {};
    m.cookie = this;
    m.registerBytes = kBar2CsbBaseAddr + 0x200U;
    m.read32 = read32;
    m.write32 = write32;
    m.barrier = barrier;
    return m;
  }

  static int read32(void *cookie, size_t offset, uint32_t *out) {
    auto *self = static_cast<Bar2CsbMock *>(cookie);
    if (offset >= kBar2CsbBaseAddr && offset < kBar2CsbBaseAddr + 0x200U) {
      const size_t idx = (offset - kBar2CsbBaseAddr) / 4U;
      *out = (self->c11Range == self->targetPageX) ? self->csbPageX[idx] : self->csbPage0[idx];
      return 0;
    }
    return -1;
  }

  static int write32(void *cookie, size_t offset, uint32_t value) {
    auto *self = static_cast<Bar2CsbMock *>(cookie);
    ++self->writes;
    if (offset == kBar2AruC11CsbRange) {
      self->c11Range = value;
      return 0;
    }
    return -1;
  }

  static int barrier(void *) { return 0; }
};

void testConstants() {
  assert(kXusbHcdBase == 0x03610000ULL && kXusbHcdSize == 0x40000ULL);
  assert(kXusbFpciBase == 0x03600000ULL && kXusbFpciSize == 0x10000ULL);
  assert(kXusbBar2Base == 0x03650000ULL && kXusbBar2Size == 0x10000ULL);
  assert(kXusbPadctlBase == 0x03520000ULL && kXusbPadctlAoBase == 0x03540000ULL);
  assert(kSmmuNiso1Base == 0x08000000ULL && kSmmuNiso1Inst1Base == 0x07000000ULL &&
         kXusbHostStreamId == 0x0eU);
  assert(kTegraGpioMainSecBase == 0x02200000ULL && kTegraGpioMainBase == 0x02210000ULL);
  assert(kTegraPinmuxPac2PageBase + kTegraPinmuxPac2Offset == 0x02448050ULL);
  assert(tegraGpioCtrlOffset(kBtEnGpioBank, kBtEnGpioPort, kBtEnGpioPin) == 0x0240U);
  assert(tegraGpioSecOffset(kBtEnGpioBank, kBtEnGpioPort, kBtEnGpioPin) == 0x0050U);
  assert(tegraGpioCtrlOffset(kPcie3v3GpioBank, kPcie3v3GpioPort, kPcie3v3GpioPin) == 0x4280U);
  assert(tegraGpioSecOffset(kPcie3v3GpioBank, kPcie3v3GpioPort, kPcie3v3GpioPin) == 0x4060U);
  assert(kXhciImanIp == 1U && kXhciImanIe == 2U && kXhciSecMaxPasses == 16U);
  assert(kFpciCfgAxiCfg == 0x0f8U && kXusbAxiCfgValue == 0x5U);
  assert(kPadctlUsb2OcMap == 0x010U && kPadctlSsOcMap == 0x014U &&
         kPadctlVbusOcMap == 0x018U && kPadctlOcDet == 0x01cU);
  assert(padctlUsb2BatChrgOtgCtl1(0) == 0x084U && padctlUsb2BatChrgOtgCtl1(3) == 0x144U);
  assert(padctlUsb2OtgCtl3(0) == 0x094U && padctlUsb2OtgCtl3(3) == 0x154U);
  assert(kPadctlBatChrgPdVreg == (1U << 6) && kPadctlBatChrgVregLev2A == (3U << 7) &&
         kPadctlBatChrgVregDirOut == (2U << 11));
  assert(kPadctlUsb2OtgLsSlew6 == ((6U << 21) | (6U << 17)) && kPadctlBiasTrkHwMode == 1U);
  assert(kXusbXhciIntid == 195U && kXusbMboxIntid == 196U && kXusbPmcWake == 76U);
  assert(kPdXusba == 10U && kPdXusbc == 12U && kResetXusbPadctl == 114U);
  assert(kClkClkM == 14U && kClkPllE == 100U && kClkUtmipPll == 103U && kClkUsb2Trk == 165U);
  assert(kClkXusbCoreHost == 267U && kClkXusbCoreSs == 268U && kClkXusbFalcon == 269U);
  assert(kClkXusbFs == 272U && kClkXusbSs == 275U);
  assert(kOrinHostUsb2Mask == 0x0eU && kOrinHostUsb3Mask == 0x07U);
  assert(kDefaultFalconClockKhz == 408000U);
  assert(kUsbHostPowerStateOn == 3U && kXusbDmaMaskBits == 40U);
  static_assert(sizeof(Usb2PortTiming) == 28U, "port-timing must be 28 bytes");
  assert(kOrinUsb2PortTiming.resumeMs == 20U && kOrinUsb2PortTiming.resumeRecoveryMs == 10U &&
         kOrinUsb2PortTiming.suspendMs == 10U && kOrinUsb2PortTiming.powerOnStabilizeMs == 100U &&
         kOrinUsb2PortTiming.resetMs == 5U && kOrinUsb2PortTiming.resetRecoveryMs == 50U &&
         kOrinUsb2PortTiming.setAddressRecoveryMs == 20U);
  // AppleUSB20XHCIPort::resetAndCreateDevice outer-loop deadline:
  // d = resetMs * (failCount + 1), margin = (d > 59) ? 5 : ((d * 205) >> 11),
  // deadline = d - margin. Must stay below Tegra234's ~10.5 ms hardware PR pulse
  // on both Attempt 0 (d=5) and Attempt 1 (d=10) so only a single PR pulse runs.
  for (uint32_t failCount = 0U; failCount <= 1U; ++failCount) {
    const uint32_t d = kOrinUsb2PortTiming.resetMs * (failCount + 1U);
    const uint32_t margin = (d > 59U) ? 5U : (((d & 0xffU) * 205U) >> 11);
    assert((d - margin) <= 9U);
  }
}

void testSplitMmio64() {
  uint32_t buf[4] = {0x11223344U, 0x55667788U, 0, 0};
  assert(splitRead64(buf, 0) == 0x5566778811223344ULL);
  assert(splitRead64(nullptr, 0) == 0ULL);
  assert(splitRead64(buf, 2) == 0ULL);
  splitWrite64(buf, 8, 0xdeadbeefcafebabeULL);
  assert(buf[2] == 0xcafebabeU);
  assert(buf[3] == 0xdeadbeefU);
  splitWrite64(nullptr, 0, 0x1234ULL);
  splitWrite64(buf, 1, 0x1234ULL);
  assert(buf[0] == 0x11223344U);
}

void testFpciPlanner() {
  const FpciConfigPlan same = planFpciConfig(
      0x00100007U, 0x0361000cU, 0x03650004U, kXusbHcdBase, kXusbBar2Base);
  assert(!same.writeCfg1 && !same.writeCfg4 && !same.writeCfg7 && !same.writeAxiCfg);
  assert(same.axiCfgValue == kXusbAxiCfgValue);

  const FpciConfigPlan fix = planFpciConfig(
      0x00100000U, 0x0000000cU, 0x00000004U, kXusbHcdBase, kXusbBar2Base, 0x0U);
  assert(fix.writeCfg4 && fix.cfg4Value == 0x0361000cU);
  assert(fix.writeCfg7 && fix.cfg7Value == 0x03650004U);
  assert(fix.writeAxiCfg && fix.axiCfgValue == kXusbAxiCfgValue);
  assert(fix.writeCfg1 && fix.cfg1Value == 0x00100007U);
}

void testBar2CsbRead() {
  Bar2CsbMock mock;
  mock.csbPage0[kCsbFalcCpuCtl / 4U] = 0x00000010U;
  mock.csbPageX[(kCsbMpIloadBaseLo & kCsbPageOffsetMask) / 4U] = 0x12340000U;
  uint32_t out = 0;
  assert(bar2CsbRead32(mock.io(), kCsbFalcCpuCtl, &out) == Status::Ok);
  assert(out == 0x00000010U && mock.c11Range == 0U);
  assert(bar2CsbRead32(mock.io(), kCsbMpIloadBaseLo, &out) == Status::Ok);
  assert(out == 0x12340000U && mock.c11Range == mock.targetPageX);
  assert(mock.writes == 2U);
}

void testMailboxProtocol() {
  const MboxMsg orig = {kMboxCmdIncFalcClock, 0x032000U};
  const uint32_t packed = mboxPack(orig);
  const MboxMsg back = mboxUnpack(packed);
  assert(back.cmd == orig.cmd && back.data == orig.data);
  assert(!mboxRequiresAck(kMboxCmdSetBw));
  assert(!mboxRequiresAck(kMboxCmdAck));
  assert(!mboxRequiresAck(kMboxCmdNak));
  assert(mboxRequiresAck(kMboxCmdIncFalcClock));

  MboxAction a = handleMboxCommand({kMboxCmdIncFalcClock, 204000U}, 0U);
  assert(a.sendReply && a.reply.cmd == kMboxCmdNak && a.reply.data == 0U);
  a = handleMboxCommand({kMboxCmdIncFalcClock, 204000U}, 204000U);
  assert(a.sendReply && a.reply.cmd == kMboxCmdAck && a.reply.data == 204000U);
  a = handleMboxCommand({kMboxCmdDecSspiClock, 120000U}, 0U);
  assert(a.sendReply && a.reply.cmd == kMboxCmdAck && a.reply.data == 120000U);
  a = handleMboxCommand({kMboxCmdSetBw, 0x123U}, 0U);
  assert(!a.sendReply && a.clearOwnerImmediately);
  a = handleMboxCommand({kMboxCmdSaveDfeCtleCtx, 1U}, 0U);
  assert(a.sendReply && a.reply.cmd == kMboxCmdAck && a.reply.data == 1U);
  a = handleMboxCommand({kMboxCmdDisableSsLfpsDetection, 2U}, 0U);
  assert(a.sendReply && a.delay500UsBeforeAck && a.reply.cmd == kMboxCmdAck && a.reply.data == 2U);
  a = handleMboxCommand({kMboxCmdEnableSsLfpsDetection, 2U}, 0U);
  assert(a.sendReply && !a.delay500UsBeforeAck && a.reply.cmd == kMboxCmdAck);
  a = handleMboxCommand({kMboxCmdStartHsicIdle, 1U}, 0U);
  assert(a.sendReply && a.reply.cmd == kMboxCmdNak);
  a = handleMboxCommand({kMboxCmdAck, 0U}, 0U);
  assert(!a.sendReply && a.clearOwnerImmediately);
  a = handleMboxCommand({99U, 0U}, 0U);
  assert(!a.sendReply && a.unknownCmd);

  // mboxSend SW -> FW happy path.
  MockMmio bar2;
  bar2.autoClearOwner = true;
  assert(mboxSend(bar2.io(), {kMboxCmdMsgEnabled, 0U}, 16U, nullptr, nullptr) == Status::Ok);
  assert(bar2.words[kBar2AruMboxDataIn / 4U] == (1U << 24));
  assert(bar2.words[kBar2AruMboxCmd / 4U] == (kMboxIntEn | kMboxDestFalc));

  // mboxSend busy when FW owns mailbox.
  bar2.words[kBar2AruMboxOwner / 4U] = kMboxOwnerFw;
  assert(mboxSend(bar2.io(), {kMboxCmdMsgEnabled, 0U}, 4U, nullptr, nullptr) == Status::Busy);

  // mboxSend reply skips owner acquire.
  assert(mboxSend(bar2.io(), {kMboxCmdAck, 7U}, 4U, nullptr, nullptr) == Status::Ok);
  assert(bar2.words[kBar2AruMboxDataIn / 4U] == ((kMboxCmdAck << 24) | 7U));

  // mboxSend timeout when owner never returns to NONE.
  bar2.autoClearOwner = false;
  bar2.words[kBar2AruMboxOwner / 4U] = kMboxOwnerNone;
  assert(mboxSend(bar2.io(), {kMboxCmdMsgEnabled, 0U}, 4U, nullptr, nullptr) == Status::Timeout);
}

void testXhciAndPadctlReadOnly() {
  MockMmio hcd;
  hcd.forbidWrites = true;
  hcd.words[kXhciCapLength / 4U] = 0x01100020U; // caplen=0x20, ver=1.10
  hcd.words[kXhciHcsParams1 / 4U] = (7U << 24) | (4U << 8) | 32U;
  hcd.words[kXhciHccParams1 / 4U] = 0x0000000dU; // AC64=1, CSZ=1, PPC=1
  hcd.words[(0x20U + kXhciOpUsbSts) / 4U] = kXhciStsHch;
  hcd.words[(0x20U + kXhciOpPageSize) / 4U] = 1U;
  hcd.words[(0x20U + kXhciOpPortScBase + 0x10U) / 4U] = kXhciPortScCcs | kXhciPortScPed | kXhciPortScPp | (3U << 10);
  XhciSnapshot snap = {};
  assert(readXhciSnapshot(hcd.io(), &snap) == Status::Ok);
  assert(snap.cap.hciVersion == 0x0110U && snap.cap.maxPorts == 7U && snap.cap.maxSlots == 32U);
  assert(snap.cap.ac64 == 1U && snap.cap.csz == 1U && snap.cap.ppc == 1U);
  assert(snap.loggedPorts == 7U);
  assert(portSpeedCode(snap.portSc[1]) == 3U);
  assert(strcmp(portSpeedName(3U), "HS") == 0);
  assert(strcmp(portSpeedName(4U), "SS") == 0);
  assert(hcd.writes == 0U);

  // Powergated controller reads all-Fs.
  hcd.words[kXhciCapLength / 4U] = 0xffffffffU;
  assert(readXhciSnapshot(hcd.io(), &snap) == Status::Unsupported);

  // Padctl read-only check.
  MockMmio pad, ao;
  pad.forbidWrites = true;
  ao.forbidWrites = true;
  // usb2-0: XUSB+OTG; usb2-1..3: XUSB+HOST; usb3-0,1,2: HOST; TERM_SEL set.
  pad.words[kPadctlUsb2PadMux / 4U] = 0x55U;
  pad.words[kPadctlUsb2PortCap / 4U] = 0x1113U;
  pad.words[kPadctlSsPortCap / 4U] = 0x0111U;
  pad.words[kPadctlUsb2OcMap / 4U] = 0x1234U;
  pad.words[kPadctlVbusOcMap / 4U] = 0x5678U;
  pad.words[kPadctlOcDet / 4U] = 0x000fU;
  for (uint32_t i = 0; i < kPadctlPortCount; ++i) {
    pad.words[padctlUsb2BatChrgOtgCtl1(i) / 4U] =
        kPadctlBatChrgVregDirOut | kPadctlBatChrgVregLev2A | i;
    pad.words[padctlUsb2OtgCtl0(i) / 4U] = kPadctlUsb2OtgTermSel;
    pad.words[padctlUsb2OtgCtl3(i) / 4U] = 0x10U + i;
  }
  PadctlSnapshot ps = {};
  assert(readPadctlSnapshot(pad.io(), ao.io(), &ps) == Status::Ok);
  assert(ps.aoValid);
  assert(ps.usb2OcMap == 0x1234U && ps.vbusOcMap == 0x5678U && ps.ocDet == 0x000fU);
  assert(ps.batChrgCtl1[2] == (kPadctlBatChrgVregDirOut | kPadctlBatChrgVregLev2A | 2U));
  assert(ps.otgCtl3[3] == 0x13U);
  assert(!isUsb2PortHost(ps, 0));
  assert(isUsb2PortHost(ps, 1));
  assert(isUsb2PortHost(ps, 2));
  assert(isUsb2PortHost(ps, 3));
  assert(pad.writes == 0U && ao.writes == 0U);

  // Padctl host planner: already-configured leaves no writes.
  PadctlHostPlan noop = planPadctlHostInit(ps);
  assert(!noop.writeMux && !noop.writeU2Cap && !noop.writeSsCap &&
         !noop.powerOnBias && noop.powerOnU2Mask == 0U &&
         noop.powerOnVregMask == 0U && noop.unclampSsMask == 0U);

  // Cold reset snapshot: programs usb2-{1,2,3} (never usb2-0) and usb3-{0,1,2} (elpg1=0xe00 leaves usb3-3).
  PadctlSnapshot cold = {};
  cold.usb2PortCap = kPadctlPortCapOtg;
  cold.ssPortCap = (kPadctlPortCapDevice << 4);
  cold.biasCtl0 = kPadctlBiasPadPd;
  cold.elpgProgram1 = 0xfffU;
  for (uint32_t i = 0; i < kPadctlPortCount; ++i) {
    cold.batChrgCtl1[i] = kPadctlBatChrgPdVreg;
    cold.otgCtl0[i] = kPadctlUsb2OtgPd | kPadctlUsb2OtgPdZi;
    cold.otgCtl1[i] = kPadctlUsb2OtgPdDr;
  }
  PadctlHostPlan coldPlan = planPadctlHostInit(cold);
  assert(coldPlan.writeMux && (coldPlan.usb2PadMux & 3U) == 0U && coldPlan.usb2PadMux == 0x54U);
  assert(coldPlan.writeU2Cap && (coldPlan.usb2PortCap & 0xfU) == kPadctlPortCapOtg &&
         coldPlan.usb2PortCap == 0x1113U);
  assert(coldPlan.writeSsCap && coldPlan.ssPortCap == 0x0111U);
  assert(coldPlan.powerOnBias);
  assert(coldPlan.powerOnU2Mask == 0x0eU && coldPlan.powerOnVregMask == 0x0eU &&
         coldPlan.unclampSsMask == 0x07U);
}

void testSmmuBypassAndRaceRetry() {
  // 1. Global bypass -> no writes.
  MockMmio smmu;
  smmu.words[kSmmuScr0 / 4U] = kSmmuScr0ClientPd;
  SmmuStreamReport rep = {};
  assert(configureSmmuStreamBypass(smmu.io(), kXusbHostStreamId, &rep) == Status::Ok);
  assert(rep.action == SmmuStreamAction::GlobalBypass && smmu.writes == 0U);

  // 2. EXIDVALID unmatched fault -> allocates slot 0 and verifies bypass.
  smmu = MockMmio{};
  smmu.words[kSmmuIdr0 / 4U] = kSmmuIdr0Sms | kSmmuIdr0Exids | (8U << 9) | 8U;
  smmu.words[kSmmuScr0 / 4U] = kSmmuScr0ExidEnable | kSmmuScr0Usfcfg;
  assert(configureSmmuStreamBypass(smmu.io(), kXusbHostStreamId, &rep) == Status::Ok);
  assert(rep.action == SmmuStreamAction::MatchedBypass && rep.matchedSlot == 0U && rep.exids == 1U);
  assert(smmu.words[kSmmuSmrBase / 4U] == kXusbHostStreamId);
  assert(smmu.words[kSmmuS2crBase / 4U] == (kSmmuS2crTypeBypass | kSmmuS2crExidValid));

  // 3. Concurrent free-slot collision with SID 0x05 RTL8125 -> retries into slot 1!
  smmu = MockMmio{};
  smmu.words[kSmmuIdr0 / 4U] = kSmmuIdr0Sms | (8U << 9) | 8U;
  smmu.words[kSmmuScr0 / 4U] = kSmmuScr0Usfcfg;
  smmu.collideSlot = 0U;
  smmu.collideCount = 1U;
  assert(configureSmmuStreamBypass(smmu.io(), kXusbHostStreamId, &rep) == Status::Ok);
  assert(rep.action == SmmuStreamAction::MatchedBypass && rep.matchedSlot == 1U);
  assert(smmu.words[kSmmuSmrBase / 4U] == (kSmmuSmrValid | 0x05U));
  assert(smmu.words[kSmmuSmrBase / 4U + 1U] == (kSmmuSmrValid | kXusbHostStreamId));

  // 4. Shared masked SMR matching 0x0e and 0x0f -> refused!
  smmu = MockMmio{};
  smmu.words[kSmmuIdr0 / 4U] = kSmmuIdr0Sms | (8U << 9) | 8U;
  smmu.words[kSmmuScr0 / 4U] = 0U;
  smmu.words[kSmmuSmrBase / 4U] = kSmmuSmrValid | (1U << 16) | 0x0eU;
  smmu.words[kSmmuS2crBase / 4U] = kSmmuS2crTypeTrans;
  assert(configureSmmuStreamBypass(smmu.io(), kXusbHostStreamId, &rep) == Status::Ambiguous);

  // 5. Pending GFSR fault -> refused!
  smmu = MockMmio{};
  smmu.words[kSmmuIdr0 / 4U] = kSmmuIdr0Sms | (8U << 9) | 8U;
  smmu.words[kSmmuGfsr / 4U] = 0x2U;
  assert(configureSmmuStreamBypass(smmu.io(), kXusbHostStreamId, &rep) == Status::Unsupported);
  assert(rep.action == SmmuStreamAction::FaultPending);
}

void testSecondaryInterrupterDrain() {
  // 1. Boot #76 regression: IMAN.IP=1 (0x3) with no ERDP advance must NOT spin 16x;
  //    it must clear IP (RW1C) while preserving IE=1 and break after 1 pass!
  uint32_t iman = kXhciImanIe | kXhciImanIp; // 0x3
  uint64_t erdp = 0x1345b8120ULL;
  uint32_t calls = 0U;
  auto rw1cWrite = [&](uint32_t v) {
    // Hardware RW1C semantics on bit 0; RW on bits 31:1.
    const uint32_t clearedIp = iman & ~(v & kXhciImanIp);
    iman = (v & ~kXhciImanIp) | (clearedIp & kXhciImanIp);
  };
  SecondaryDrainResult res = drainSecondaryInterrupter(
      kXhciSecMaxPasses, [&]() { return iman; }, rw1cWrite, [&]() { return erdp; },
      [&]() { ++calls; });
  assert(!res.progressed && res.passes == 1U && res.drains == 0U && res.ipClears == 1U);
  assert(calls == 1U && iman == kXhciImanIe);

  // 2. Worst-case stuck IMAN.IP (hardware refuses to clear IP) + no ERDP advance ->
  //    STILL breaks after 1 pass (zero busy-loop)!
  iman = kXhciImanIe | kXhciImanIp;
  calls = 0U;
  res = drainSecondaryInterrupter(
      kXhciSecMaxPasses, [&]() { return iman; }, [&](uint32_t) {}, [&]() { return erdp; },
      [&]() { ++calls; });
  assert(!res.progressed && res.passes == 1U && res.drains == 0U && calls == 1U);

  // 3. Normal burst: 2 pending TRBs advance ERDP on passes 0 and 1, then stop on pass 2.
  iman = 0x00001000U | kXhciImanIe | kXhciImanIp; // preserve RsvdP + IE
  erdp = 0x1345b8100ULL;
  uint32_t pendingEvents = 2U;
  calls = 0U;
  res = drainSecondaryInterrupter(
      kXhciSecMaxPasses, [&]() { return iman; }, rw1cWrite, [&]() { return erdp; },
      [&]() {
        ++calls;
        if (pendingEvents > 0U) {
          --pendingEvents;
          erdp += 16ULL;
          if (pendingEvents > 0U) iman |= kXhciImanIp; // second event arrives
        }
      });
  assert(res.progressed && res.passes == 3U && res.drains == 2U && res.ipClears == 2U);
  assert(calls == 3U && res.erdpBefore == 0x1345b8100ULL && res.erdpAfter == 0x1345b8120ULL);
  assert(iman == (0x00001000U | kXhciImanIe));

  // 4. Idle ring (IMAN.IP=0, ERDP unchanged): zero IMAN writes, 1 handler check.
  uint32_t imanWrites = 0U;
  calls = 0U;
  res = drainSecondaryInterrupter(
      kXhciSecMaxPasses, [&]() { return iman; }, [&](uint32_t) { ++imanWrites; },
      [&]() { return erdp; }, [&]() { ++calls; });
  assert(!res.progressed && res.passes == 1U && res.drains == 0U && res.ipClears == 0U);
  assert(imanWrites == 0U && calls == 1U);

  // 5. EHB toggle only (low 4 bits of ERDP change, pointer address unchanged) -> no spin.
  calls = 0U;
  erdp = 0x1345b8128ULL;
  res = drainSecondaryInterrupter(
      kXhciSecMaxPasses, [&]() { return kXhciImanIe; }, [&](uint32_t) {},
      [&]() { return erdp; }, [&]() {
        ++calls;
        erdp = 0x1345b8120ULL; // clears EHB only
      });
  assert(!res.progressed && res.passes == 1U && res.drains == 0U && calls == 1U);

  // 6. Continuous burst caps cleanly at maxPasses (16).
  calls = 0U;
  erdp = 0x1345b8000ULL;
  res = drainSecondaryInterrupter(
      kXhciSecMaxPasses, [&]() { return kXhciImanIe; }, [&](uint32_t) {},
      [&]() { return erdp; }, [&]() {
        ++calls;
        erdp += 16ULL;
      });
  assert(res.progressed && res.passes == kXhciSecMaxPasses && res.drains == kXhciSecMaxPasses);
  assert(calls == kXhciSecMaxPasses);

  // 7. clearImanPending preserves IE and RsvdP while writing bit 0=1 when set.
  uint32_t irRegs[8] = {0x0000a003U, 0, 0, 0, 0, 0, 0, 0};
  assert(clearImanPending(irRegs));
  assert(irRegs[0] == 0x0000a003U);
  irRegs[0] = 0x0000a002U;
  assert(!clearImanPending(irRegs));
  assert(!clearImanPending(nullptr));

  // 8. Idle-skip fast path (forceCheck=false): when IMAN.IP==0 and ERDP.EHB==0,
  //    skip handler completely (0 calls, skipped=true).
  calls = 0U;
  iman = kXhciImanIe; // IP=0
  erdp = 0x1345b8120ULL; // EHB=0
  assert(!secondaryInterrupterHasPending(iman, erdp));
  res = drainSecondaryInterrupter(
      kXhciSecMaxPasses, [&]() { return iman; }, rw1cWrite, [&]() { return erdp; },
      [&]() { ++calls; }, /*forceCheck=*/false);
  assert(res.skipped && !res.progressed && res.passes == 0U && res.drains == 0U && calls == 0U);

  // 9. ERDP.EHB=1 with IMAN.IP=0 (e.g. IMOD pending) still invokes handler even when forceCheck=false!
  calls = 0U;
  erdp = 0x1345b8120ULL | kXhciErdpEhb;
  assert(secondaryInterrupterHasPending(iman, erdp));
  res = drainSecondaryInterrupter(
      kXhciSecMaxPasses, [&]() { return iman; }, rw1cWrite, [&]() { return erdp; },
      [&]() {
        ++calls;
        if (calls == 1U) erdp = 0x1345b8130ULL; // consumes TRB and clears EHB
      },
      /*forceCheck=*/false);
  assert(!res.skipped && res.progressed && res.drains == 1U && calls == 2U);

  // 10. Tuned secondary poll cadence bounds (500 us active / 2 ms idle).
  static_assert(kXhciSecActivePollUs == 500U, "active secondary poll should be 500 us (2 kHz)");
  static_assert(kXhciSecIdlePollUs == 2000U, "idle secondary poll should be 2000 us (2 ms)");
}

void testBluetoothGpioAndPinmux() {
  // 1. Pinmux planner for spi5_mosi_pac2: clears SFIO_SEL, TRISTATE, E_INPUT, LPDR;
  //    sets RSVD3 + PULL_UP while preserving SCHMT/DRV_TYPE bits.
  const uint32_t sfioTristate = 0x00003000U | kPinmuxSfioSelBit | kPinmuxTristateBit |
                                kPinmuxEInputBit | kPinmuxLpdrBit | (1U << 2);
  const uint32_t planned = planPinmuxGpioOutput(sfioTristate);
  assert((planned & kPinmuxSfioSelBit) == 0U);
  assert((planned & kPinmuxTristateBit) == 0U);
  assert((planned & kPinmuxEInputBit) == 0U);
  assert((planned & kPinmuxLpdrBit) == 0U);
  assert((planned & kPinmuxPmMask) == kPinmuxPmRsvd3);
  assert((planned & kPinmuxPupdMask) == kPinmuxPupdPullUp);
  assert((planned & 0x00003000U) == 0x00003000U); // preserves unrelated bits

  // 2. Security VM/SCR accessibility checks (gpio-tegra186.c has_vm_support=true).
  assert(tegraGpioIsAccessible(0x3U, 0x0U));
  assert(tegraGpioIsAccessible(0x3U, kGpioScrSecRen | kGpioScrSecG1r | kGpioScrSecWen | kGpioScrSecG1w));
  assert(!tegraGpioIsAccessible(0x1U, 0x0U)); // missing VM write
  assert(!tegraGpioIsAccessible(0x3U, kGpioScrSecWen)); // missing G1W
  assert(!tegraGpioIsAccessible(0x3U, kGpioScrSecRen)); // missing G1R
  assert(!tegraGpioIsAccessible(0xffffffffU, 0x0U));

  // 3. Drive PAC.02 (bank=0, port=1, pin=2) HIGH from floating disabled state.
  MockMmio sec, gpio;
  const size_t secOff = tegraGpioSecOffset(kBtEnGpioBank, kBtEnGpioPort, kBtEnGpioPin);
  const size_t ctrlOff = tegraGpioCtrlOffset(kBtEnGpioBank, kBtEnGpioPort, kBtEnGpioPin);
  sec.words[(secOff + kGpioVmOff) / 4U] = 0x3U;
  sec.words[(secOff + kGpioScrOff) / 4U] = 0x0U;
  gpio.words[(ctrlOff + kGpioEnableConfigOff) / 4U] = 0x0U;
  gpio.words[(ctrlOff + kGpioOutputControlOff) / 4U] = kGpioOutputFloatedBit;
  gpio.words[(ctrlOff + kGpioOutputValueOff) / 4U] = 0x0U;

  TegraGpioState before = {}, after = {};
  assert(enableTegraGpioOutputHigh(sec.io(), gpio.io(),
                                   kBtEnGpioBank, kBtEnGpioPort, kBtEnGpioPin,
                                   &before, &after) == Status::Ok);
  assert(before.accessible && before.outVal == 0U && before.outCtrl == kGpioOutputFloatedBit);
  assert((after.outVal & kGpioOutputHighBit) != 0U);
  assert((after.outCtrl & kGpioOutputFloatedBit) == 0U);
  assert((after.enCfg & (kGpioEnableBit | kGpioOutBit)) == (kGpioEnableBit | kGpioOutBit));
  assert(gpio.writes == 3U);

  // 4. Firewall-locked GPIO refuses writes cleanly!
  gpio.forbidWrites = true;
  sec.words[(secOff + kGpioScrOff) / 4U] = kGpioScrSecWen; // write locked
  assert(enableTegraGpioOutputHigh(sec.io(), gpio.io(),
                                   kBtEnGpioBank, kBtEnGpioPort, kBtEnGpioPin,
                                   &before, &after) == Status::Unsupported);
  assert(!before.accessible);
}

} // namespace

int main() {
  testConstants();
  testSplitMmio64();
  testFpciPlanner();
  testBar2CsbRead();
  testMailboxProtocol();
  testXhciAndPadctlReadOnly();
  testSmmuBypassAndRaceRetry();
  testSecondaryInterrupterDrain();
  testBluetoothGpioAndPinmux();
  puts("test_usb_xhci: PASS (9 suites)");
  return 0;
}
