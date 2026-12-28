// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for Tegra234 NVDisplay hardware VBlank, RG_DPCA phase tracker,
// SMMU_ISO inspector/page-table builder, and NVC67E/NVC67A encoders (package/OrinDisplayRegs.h).
// Build: clang++ -std=c++20 -Wall -Wextra -Werror -Ipackage tests/test_display_nvdisplay.cpp -o /home/xxnuo/projects/UniXNU/.tmp/nvdisplay/test_display_nvdisplay

#include <cassert>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "OrinDisplayRegs.h"
#include "OrinDisplayDce.h"

using namespace orin_disp;

namespace {

struct FakeMmio {
    std::unordered_map<uint32_t, uint32_t> regs;
    std::vector<uint32_t> reads;
    std::vector<std::pair<uint32_t, uint32_t>> writes;
    uint32_t dpcaHead0Step = 0U;
    bool advanceDpcaOnDelay = false;
    uint32_t cursFreeCount = 0U;
    uint32_t cursFreePollsBeforeReady = 0U;
    uint32_t barrierCount = 0U;
};

uint32_t fakeRead32(void *ctx, uint32_t off) {
    auto *m = static_cast<FakeMmio *>(ctx);
    m->reads.push_back(off);
    if (off == udispCursAssy(0U) + kCursMethFree) {
        if (m->cursFreePollsBeforeReady > 0U) {
            --m->cursFreePollsBeforeReady;
            return 0U;
        }
        return m->cursFreeCount;
    }
    auto it = m->regs.find(off);
    return (it == m->regs.end()) ? 0U : it->second;
}

void fakeWrite32(void *ctx, uint32_t off, uint32_t val) {
    auto *m = static_cast<FakeMmio *>(ctx);
    m->writes.push_back({off, val});
    // W1C registers: FE_EVT_STAT_HEAD_TIMING(0..3)
    if (off >= regFeEvtStatHeadTiming(0U) && off < regFeEvtStatHeadTiming(kMaxHeads)) {
        const uint32_t h = (off - regFeEvtStatHeadTiming(0U)) / 4U;
        m->regs[off] &= ~val;
        m->regs[regFeRmIntrStatHeadTiming(h)] &= ~val;
        if (m->regs[regFeRmIntrStatHeadTiming(h)] == 0U) {
            m->regs[kRegFeRmIntrDispatch] &= ~(1U << h);
        }
        return;
    }
    // W1S register: FE_EVT_EN_SET_HEAD_TIMING(0..3)
    if (off >= regFeEvtEnSetHeadTiming(0U) && off < regFeEvtEnSetHeadTiming(kMaxHeads)) {
        m->regs[off] |= val;
        return;
    }
    m->regs[off] = val;
}

void fakeBarrier(void *ctx) {
    auto *m = static_cast<FakeMmio *>(ctx);
    ++m->barrierCount;
}

void fakeDelayUs(void *ctx, uint32_t) {
    auto *m = static_cast<FakeMmio *>(ctx);
    if (m->advanceDpcaOnDelay) {
        m->regs[regRgDpca(0U)] += m->dpcaHead0Step;
    }
}

MmioOps makeOps(FakeMmio *m) {
    return {m, fakeRead32, fakeWrite32, fakeBarrier, fakeDelayUs};
}

void testRegisterOffsets() {
    // Verify Tegra234 v04_02 base adjust (-0x610000) matches official nv-tegra headers.
    static_assert(kRegFeSwSysCap == 0x30000U);
    static_assert(kRegFeSwSysCapB == 0x30004U);
    static_assert(kRegFeSwIhubCommonCapA == 0x30010U);
    static_assert(kRegFeSwIhubCommonCapC == 0x30018U);
    static_assert(regFeSwPostcompHeadHdrCapA(0U) == 0x30680U);
    static_assert(regFeSwPostcompHeadHdrCapB(0U) == 0x30684U);
    static_assert(regFeSwPostcompHeadHdrCapC(0U) == 0x30688U);
    static_assert(regFeSwPrecompWinPipeHdrCapA(0U) == 0x30780U);
    static_assert(regFeSwPrecompWinPipeHdrCapB(0U) == 0x30784U);
    static_assert(kLutCtrlDirect10Identity == 0x00040508U);
    static_assert(kLutCtrlDirect10IdentityInterp == 0x00040509U);
    static_assert(kWinCompFactorOpaque == 0x00000011U);
    static_assert(kWinCompFactorPremultAlpha == 0x00000712U);
    static_assert(kRegSfUser0Base == 0xE0000U);
    static_assert(regFeEvtStatHeadTiming(0U) == 0x1800U);
    static_assert(regFeEvtStatHeadTiming(1U) == 0x1804U);
    static_assert(regFeEvtEnSetHeadTiming(0U) == 0x1980U);
    static_assert(regFeRmIntrStatHeadTiming(0U) == 0x1C00U);
    static_assert(regFeRmIntrMskHeadTiming(0U) == 0x1CC0U);
    static_assert(regFeGspIntrMskHeadTiming(0U) == 0x1D40U);
    static_assert(regFeRmIntrEnHeadTiming(0U) == 0x1D80U);
    static_assert(kRegFeRmIntrDispatch == 0x1EC0U);
    static_assert(regPostcompLoadVCounter(0U) == 0x611CU);
    static_assert(regRgStatus(0U) == 0x6314U);
    static_assert(regRgStatus(1U) == 0x6B14U);
    static_assert(regRgDpca(0U) == 0x6330U);
    static_assert(regRgDpca(1U) == 0x6B30U);
    static_assert(regRgLineBIntr(0U) == 0x634CU);
    static_assert(udispWinAssy(0U) == 0x80000U);
    static_assert(udispWinArmed(0U) == 0x80800U);
    static_assert(udispCursAssy(0U) == 0xC8000U);
    static_assert(kNvdisplayIntid == 448U);
}

void testReadOnlyProbeAndActiveHead() {
    FakeMmio m;
    // Populate ONLY official T234D CCPLEX-open apertures:
    //   0x30000 (FE_SW), 0x78000..0xC8008 (UDISP), 0xE0000 (SF_USER).
    m.regs[kRegFeSwSysCap] = 0x3U;  // Heads 0 & 1 exist (NVC373_SYS_CAP)
    m.regs[kRegFeSwSysCapB] = 0x3FU; // 6 windows exist (NVC373_SYS_CAPB)
    m.regs[kUdispCoreArmed] = 0x12340001U;
    m.regs[udispWinAssy(0U) + kWinMethPut] = 0x10U;
    m.regs[udispWinAssy(0U) + kWinMethGet] = 0x10U;
    m.regs[udispWinArmed(0U) + kWinMethSetSize] = (1080U << 16) | 1920U;
    m.regs[udispWinArmed(0U) + kWinMethSetParams] = kWinFmtX8R8G8B8;
    m.regs[udispWinArmed(0U) + kWinMethSetPlanarStor0] = (8192U >> 6);
    m.regs[udispWinArmed(0U) + kWinMethSetCtxDmaIso0] = 0xC1000001U;
    m.regs[udispWinArmed(0U) + kWinMethSetOffset0] = 0x1035E000U;
    m.cursFreeCount = 16U;
    m.regs[kRegSfUser0Base] = 0xCAFE0000U;

    // 1. Default kProbeAllSafe MUST NEVER read any offset < 0x30000 (DCE-owned CBB firewalled range!).
    const DisplayProbeSnapshot safeSnap = probeNvdisplayReadOnly(makeOps(&m), kProbeAllSafe);
    assert(safeSnap.valid);
    assert(safeSnap.swSysCap == 0x3U && safeSnap.swSysCapB == 0x3FU);
    assert(safeSnap.coreArmed0 == 0x12340001U);
    assert(safeSnap.win0Put == 0x10U && safeSnap.win0Get == 0x10U);
    assert(safeSnap.win0ArmedSize == ((1080U << 16) | 1920U));
    assert(safeSnap.win0ArmedParams == kWinFmtX8R8G8B8);
    assert(safeSnap.win0ArmedPlanar == (8192U >> 6));
    assert(safeSnap.win0ArmedCtxDma == 0xC1000001U);
    assert(safeSnap.win0ArmedOffset == 0x1035E000U);
    assert(safeSnap.curs0Free == 16U);
    assert(safeSnap.sfUser0 == 0xCAFE0000U);
    assert(m.writes.empty());
    for (uint32_t off : m.reads) {
        assert(off >= 0x30000U);
    }

    // 2. Explicit opt-in RG_DPCA probe detects moving head when requested.
    m.regs[regRgDpca(0U)] = (42U << 16) | 300U;
    m.regs[regPostcompLoadVCounter(0U)] = 123U;
    m.advanceDpcaOnDelay = true;
    m.dpcaHead0Step = 8U;

    const DisplayProbeSnapshot snap = probeNvdisplayReadOnly(makeOps(&m), kProbeAllSafe | kProbeRgDpca);
    assert(snap.valid);
    assert(snap.activeHead == 0);
    assert(snap.heads[0].exists && snap.heads[0].moving);
    assert(snap.heads[0].loadvCounter == 123U);
    assert(snap.heads[1].exists && !snap.heads[1].moving);
    assert(dpcaLineCnt(snap.heads[0].dpca0) == 300U);
    assert(dpcaLineCnt(snap.heads[0].dpca1) == 308U);
    assert(dpcaFrmCnt(snap.heads[0].dpca1) == 42U);
    assert(m.writes.empty()); // Strictly read-only!

    // Unclocked bus error (0xFFFFFFFF) must fail safely.
    FakeMmio dead;
    dead.regs[kRegFeSwSysCap] = 0xFFFFFFFFU;
    dead.regs[kRegFeSwSysCapB] = 0xFFFFFFFFU;
    const DisplayProbeSnapshot deadSnap = probeNvdisplayReadOnly(makeOps(&dead), kProbeAllSafe);
    assert(!deadSnap.valid);
    assert(deadSnap.activeHead == -1);
}

void testDceSafeEventSelectionAndIrq() {
    // 1. GSP mask = 0 -> auto selects VBLANK (bit 2).
    assert(selectSafeVblankEventBit(0U, VblankEventChoice::Auto) == kHeadEvtVblank);
    // 2. GSP claims VBLANK -> auto selects LAST_DATA (bit 1).
    assert(selectSafeVblankEventBit(kHeadEvtVblank, VblankEventChoice::Auto) == kHeadEvtLastData);
    // 3. GSP claims VBLANK + LAST_DATA -> auto selects RG_LINE_B (bit 6).
    assert(selectSafeVblankEventBit(kHeadEvtVblank | kHeadEvtLastData, VblankEventChoice::Auto) == kHeadEvtRgLineB);
    // 4. Explicit overrides honored.
    assert(selectSafeVblankEventBit(0xFFFFFFFFU, VblankEventChoice::Vblank) == kHeadEvtVblank);
    assert(selectSafeVblankEventBit(0U, VblankEventChoice::RgLineB) == kHeadEvtRgLineB);

    // Full arm -> IRQ -> spurious -> disarm cycle with RG_LINE_B fallback (GSP owns VBLANK+LAST_DATA).
    FakeMmio m;
    const uint32_t head = 0U;
    m.regs[regFeGspIntrMskHeadTiming(head)] = kHeadEvtVblank | kHeadEvtLastData;
    m.regs[regFeRmIntrMskHeadTiming(head)] = kHeadEvtLoadV; // pre-existing bit must be preserved
    m.regs[regFeRmIntrEnHeadTiming(head)] = 0U;
    m.regs[regRgLineBIntr(head)] = 0x0000FFFFU;

    VblankController vb;
    assert(vb.init(makeOps(&m), head, 1080U, VblankEventChoice::Auto));
    assert(vb.eventBit == kHeadEvtRgLineB);

    vb.arm(true);
    assert(vb.armed);
    assert(m.regs[regRgLineBIntr(head)] == (kRgLineIntrEnableBit | 1080U));
    assert((m.regs[regFeRmIntrMskHeadTiming(head)] & (kHeadEvtLoadV | kHeadEvtRgLineB)) ==
           (kHeadEvtLoadV | kHeadEvtRgLineB));
    assert((m.regs[regFeRmIntrEnHeadTiming(head)] & kHeadEvtRgLineB) != 0U);
    // GSP mask MUST NOT have been modified!
    assert(m.regs[regFeGspIntrMskHeadTiming(head)] == (kHeadEvtVblank | kHeadEvtLastData));

    // Spurious IRQ when dispatch is 0 -> returns false.
    assert(!vb.handleIrq(1000ULL));
    assert(vb.spuriousCount == 1ULL);
    assert(vb.irqCount == 0ULL);

    // Real IRQ with unrelated VBLANK bit also pending -> clears ONLY RG_LINE_B!
    m.regs[kRegFeRmIntrDispatch] = (1U << head);
    m.regs[regFeEvtStatHeadTiming(head)] = kHeadEvtVblank | kHeadEvtRgLineB;
    m.regs[regFeRmIntrStatHeadTiming(head)] = kHeadEvtVblank | kHeadEvtRgLineB;
    m.regs[regRgDpca(head)] = (77U << 16) | 1080U;

    assert(vb.handleIrq(240000ULL));
    assert(vb.irqCount == 1ULL);
    assert(vb.lastVblankAbs == 240000ULL);
    assert(vb.lastDpca == ((77U << 16) | 1080U));
    // Verify VBLANK bit was NOT cleared by our W1C write!
    assert((m.regs[regFeEvtStatHeadTiming(head)] & kHeadEvtRgLineB) == 0U);
    assert((m.regs[regFeEvtStatHeadTiming(head)] & kHeadEvtVblank) == kHeadEvtVblank);

    // Disarm restores original RM mask and RG_LINE_B_INTR.
    vb.arm(false);
    assert(!vb.armed);
    assert(m.regs[regFeRmIntrEnHeadTiming(head)] == 0U);
    assert(m.regs[regFeRmIntrMskHeadTiming(head)] == kHeadEvtLoadV);
    assert(m.regs[regRgLineBIntr(head)] == 0x0000FFFFU);
}

void testRgDpcaPhaseTracker() {
    RgDpcaPhaseTracker tr;
    tr.reset(1080U, 60U);
    assert(tr.vTotal == 1125U);
    assert(tr.nominalPeriodUs == 16666U);

    // Initial sample does not trigger wrap.
    assert(!tr.observe((10U << 16) | 500U, 100000ULL));
    // Same frame, scanline advances -> no wrap, remaining delay shrinks.
    assert(!tr.observe((10U << 16) | 1000U, 107400ULL));
    const uint32_t estLate = tr.estimateNextVblankUs((10U << 16) | 1000U);
    assert(estLate >= 1500U && estLate <= 2200U);

    // Frame wraps 10 -> 11.
    assert(tr.observe((11U << 16) | 5U, 109250ULL));
    // Next wrap 11 -> 12 after 16667 us measures period.
    assert(tr.observe((12U << 16) | 6U, 125917ULL));
    assert(tr.measuredPeriodUs == 16667U);
    // 16-bit FRM_CNT wrap 0xFFFF -> 0x0000 works cleanly.
    assert(tr.observe((0xFFFFU << 16) | 2U, 142584ULL));
    assert(tr.observe((0x0000U << 16) | 3U, 159251ULL));
}

void testSmmuIsoInspectAndStage1Table() {
    FakeMmio smmu;
    // Test EXIDS active with SID 0x01 matched in slot 3 (translation type 0).
    smmu.regs[kSmmuIdr0] = kSmmuIdr0Exids | 64U;
    smmu.regs[kSmmuScr0] = kSmmuScr0ExidEnable; // translation enabled (CLIENTPD=0)
    smmu.regs[kSmmuSmrBase + 3U * 4U] = kSidIsoNvdisplay; // exact match mask=0
    smmu.regs[kSmmuS2crBase + 3U * 4U] = kSmmuS2crExidValid | (kSmmuS2crTypeTrans << kSmmuS2crTypeShift);

    const SmmuSidReport rep = inspectSmmu500Sid(makeOps(&smmu), kSidIsoNvdisplay);
    assert(rep.valid && !rep.clientPdBypass && rep.exidsActive);
    assert(rep.sidMatched && rep.matchedSlot == 3 && rep.s2crType == kSmmuS2crTypeTrans);

    // Unmatched SID returns sidMatched=false.
    const SmmuSidReport repOther = inspectSmmu500Sid(makeOps(&smmu), kSidNisoNvdisplay);
    assert(repOther.valid && !repOther.sidMatched);

    // Build 12-slot Stage-1 L3 leaves for a 4-page scattered surface.
    const uint64_t pages[4] = {0x100000000ULL, 0x100010000ULL, 0x200040000ULL, 0x1035E00000ULL};
    std::vector<uint64_t> l3(kScanoutSlotMaxPages, 0xDEADBEEFULL);
    const uint32_t iova = buildSmmuIsoSlotLeaves(2U, pages, 4U, l3.data(), static_cast<uint32_t>(l3.size()));
    assert(iova == scanoutSlotIova(2U));
    assert(iova == 0x84000000U); // 0x80000000 + 2 * 0x02000000 (32 MiB stride)
    assert(scanoutSlotIova(11U) == 0x96000000U);
    assert(l3[0] == (0x100000000ULL | kSmmuIsoPtePageRoNc));
    assert(l3[3] == (0x1035E00000ULL | kSmmuIsoPtePageRoNc));
    assert(l3[4] == 0ULL); // Trailing leaves cleared

    // Misaligned page or out-of-range PA (>40-bit) must be rejected.
    const uint64_t badAlign[1] = {0x100000100ULL};
    assert(buildSmmuIsoSlotLeaves(0U, badAlign, 1U, l3.data(), static_cast<uint32_t>(l3.size())) == 0U);
    const uint64_t badHigh[1] = {1ULL << 41};
    assert(buildSmmuIsoSlotLeaves(0U, badHigh, 1U, l3.data(), static_cast<uint32_t>(l3.size())) == 0U);
    assert(buildSmmuIsoSlotLeaves(kScanoutSlots, pages, 4U, l3.data(), static_cast<uint32_t>(l3.size())) == 0U);

    // Build 3-level (39-bit VA, 4K granule) Stage-1 skeleton with 0x1035E00000 boot FB identity map + LUT window.
    static uint64_t l1[512], l2Slots[512], l2Boot[512], l3All[kScanoutSlots * kScanoutSlotMaxPages], l3Lut[512];
    assert(smmuPageSize(kSmmuIdr1PageSize64k) == 0x10000U);
    assert(smmuCbOffset(kSmmuIdr1PageSize64k | (2U << kSmmuIdr1NumPageNdxShift), 0U) == (8U * 0x10000U));
    assert(buildSmmuIsoS1Tables(l1, l2Slots, 0x120001000ULL, l2Boot, 0x120002000ULL,
                                l3All, 0x120010000ULL, 0x1035E00000ULL, 0x870000ULL,
                                l3Lut, 0x120200000ULL, 0x120300000ULL, kLutPages));
    assert(l1[2] == (0x120001000ULL | kSmmuIsoPteTable));
    assert(l1[64] == (0x120002000ULL | kSmmuIsoPteTable));
    // 0x1035E00000..0x1036670000 spans 5 x 2 MiB blocks starting at L2 index 0x1AF.
    assert(l2Boot[0x1AF] == (0x1035E00000ULL | kSmmuIsoBlockRoNc));
    assert(l2Boot[0x1B3] == (0x1036600000ULL | kSmmuIsoBlockRoNc));
    assert(l2Boot[0x1B4] == 0ULL);
    // Slot 2 starts at L2 index 32 (2 * 16 L3 tables) -> l3All[32 * 512]
    assert(l2Slots[32] == ((0x120010000ULL + 32ULL * 4096ULL) | kSmmuIsoPteTable));
    // LUT window starts at L2 index 192 (0x98000000) -> l3Lut[0..7]
    assert(kLutIovaBase == 0x98000000U);
    assert(l2Slots[kLutIovaL2Index] == (0x120200000ULL | kSmmuIsoPteTable));
    assert(l3Lut[0] == (0x120300000ULL | kSmmuIsoPtePageRoNc));
    assert(l3Lut[7] == (0x120307000ULL | kSmmuIsoPtePageRoNc));
    assert(l3Lut[8] == 0ULL);
    // Reject boot FB in the same 1 GiB region as scanout slots (0x80000000).
    assert(!buildSmmuIsoS1Tables(l1, l2Slots, 0x120001000ULL, l2Boot, 0x120002000ULL,
                                 l3All, 0x120010000ULL, 0x80000000ULL, 0x870000ULL));
}

void testC67eFlipAndC67aCursorEncoders() {
    WindowFlipParams fp = {};
    fp.ctxDmaHandle = 0xCAFE0001U;
    fp.surfaceOffsetBytes = 0x81000000ULL;
    fp.width = 1920U;
    fp.height = 1080U;
    fp.strideBytes = 7680U; // 1920*4 = 7680 (multiple of 64)
    fp.format = kWinFmtA8R8G8B8;
    fp.tearing = false;

    uint32_t push[32] = {};
    const uint32_t words = encodeC67eWindowFlip(fp, push, 32U);
    assert(words == 14U);
    assert(push[0] == c67eDmaMethodHeader(kWinMethSetPresentCtrl, 1U));
    assert(push[1] == 1U); // non-tearing, min_present_interval=1
    assert(push[2] == c67eDmaMethodHeader(kWinMethSetSize, 1U));
    assert(push[3] == ((1080U << 16) | 1920U));
    assert(push[6] == c67eDmaMethodHeader(kWinMethSetPlanarStor0, 1U));
    assert(push[7] == (7680U >> 6));
    assert(push[10] == c67eDmaMethodHeader(kWinMethSetOffset0, 1U));
    assert(push[11] == (0x81000000U >> 8));
    assert(push[12] == c67eDmaMethodHeader(kWinMethUpdate, 1U));
    assert(push[13] == 0U);

    // Reject unaligned offset or non-64B stride.
    WindowFlipParams bad = fp;
    bad.surfaceOffsetBytes = 0x81000080ULL;
    assert(encodeC67eWindowFlip(bad, push, 32U) == 0U);
    bad = fp;
    bad.strideBytes = 7684U;
    assert(encodeC67eWindowFlip(bad, push, 32U) == 0U);

    // C67A Cursor PIO move with FREE polling.
    FakeMmio m;
    m.cursFreePollsBeforeReady = 3U;
    m.cursFreeCount = 4U;
    assert(moveCursorC67aPio(makeOps(&m), 0U, -16, 420));
    assert(m.regs[udispCursAssy(0U) + kCursMethHotSpotOut0] ==
           ((static_cast<uint32_t>(420U) << 16) | static_cast<uint16_t>(int16_t(-16))));
    assert(m.regs[udispCursAssy(0U) + kCursMethUpdate] == 0U);
    assert(m.barrierCount == 1U);

    // Timeout if FREE stays 0.
    m.cursFreePollsBeforeReady = 100U;
    assert(!moveCursorC67aPio(makeOps(&m), 0U, 10, 20, 5U));
}

void testDceHspIvcAndRmRpcProtocol() {
    using namespace orin_dce;

    // 1. Verify Tegra234 DCE HSP register offsets (hw_hsp_dce.h) & GIC SPI 377.
    static_assert(kDceIntidCcplex == 409U);
    static_assert(kHspBaseOff + hspIntIeOff(kDceCcplexHspIeIdx) == 0x150104U);
    static_assert(kHspBaseOff + kHspIntIrOff == 0x150304U);
    static_assert(kHspBaseOff + hspSmOff(kMboxBootCmd) == 0x190000U);
    static_assert(kHspBaseOff + hspSmOff(kMboxIrq) == 0x198000U);
    static_assert(kHspBaseOff + hspSsStateOff(0U) == 0x1A0000U);

    // 2. Verify IVC region layout fits cleanly in 64 KiB power-of-2 AST window.
    constexpr DceIpcRegionLayout layout = computeDceIpcLayout();
    static_assert(layout.admin.nframes == 4U && layout.admin.frameSz == 2048U);
    static_assert(layout.disprm.nframes == 1U && layout.disprm.frameSz == 4096U);
    static_assert(layout.rmNotify.nframes == 4U && layout.rmNotify.frameSz == 4096U);
    static_assert(layout.astSizePow2 == 65536U);
    static_assert(layout.usedBytes <= layout.astSizePow2);

    // 3. Allocate aligned backing region and test IVC SYNC -> ACK -> ESTABLISHED handshake + TX/RX.
    std::vector<uint8_t> mem(layout.astSizePow2, 0U);
    const uint64_t iovaBase = 0x0000000180000000ULL;
    TegraIvcChannel adminCh;
    adminCh.init(mem.data(), iovaBase, layout.admin);

    // Build 14-step HSP bootstrap plan and validate key commands.
    const DceBootstrapPlan plan = buildBootstrapPlan(kSidDce, iovaBase, layout.astSizePow2, adminCh);
    assert(plan.count == kBootstrapStepCount);
    assert(plan.cmds[0] == encodeBootCmd(kBootCmdVersion));
    assert(plan.cmds[1] == encodeBootCmd(kBootCmdSetSid, kSidDce));
    assert(plan.cmds[13] == encodeBootCmd(kBootCmdChannelInit));

    // Simulate Tegra IVC reset handshake with mock DCE R5 peer (matches tegra_ivc_notified).
    adminCh.resetStart();
    assert(adminCh.txHdr()->tx.state == kIvcStateSync);
    assert(!adminCh.canWrite());
    // DCE responds with ACK on its TX (= our RX).
    adminCh.rxHdr()->tx.state = kIvcStateAck;
    assert(!adminCh.pollNotified()); // Transitions tx -> ESTABLISHED, waits for peer ESTABLISHED
    assert(adminCh.txHdr()->tx.state == kIvcStateEstab);
    // DCE observes our ESTABLISHED and transitions its TX -> ESTABLISHED.
    adminCh.rxHdr()->tx.state = kIvcStateEstab;
    assert(adminCh.pollNotified());
    assert(adminCh.synced);
    assert(adminCh.canWrite());

    // Send a DCE_ADMIN_CMD_IPC_CREATE frame and verify peer reads exact payload.
    DceAdminIpcCmd cmd = {};
    cmd.cmd = kAdminCmdIpcCreate;
    cmd.args.ipcCreate.type = kDceIpcTypeDispRm;
    cmd.args.ipcCreate.rdIova = iovaBase + layout.disprm.txOff;
    cmd.args.ipcCreate.wrIova = iovaBase + layout.disprm.rxOff;
    cmd.args.ipcCreate.fsize = layout.disprm.frameSz;
    cmd.args.ipcCreate.nFrames = layout.disprm.nframes;
    assert(adminCh.writeFrame(&cmd, sizeof(cmd)));
    assert(adminCh.txHdr()->tx.count == 1U);

    // Mock DCE R5 writes a DCE_ADMIN_IPC_RESP back into our rx ring.
    DceAdminIpcResp resp = {};
    resp.error = kDceErrCoreSuccess;
    resp.args.version = 4U;
    uint8_t *rxSlot = mem.data() + layout.admin.rxOff + sizeof(TegraIvcHeader);
    DceIpcHeader rHdr = {static_cast<uint32_t>(sizeof(resp))};
    std::memcpy(rxSlot, &rHdr, sizeof(rHdr));
    std::memcpy(rxSlot + sizeof(rHdr), &resp, sizeof(resp));
    adminCh.rxHdr()->tx.count = 1U;

    DceAdminIpcResp rxOut = {};
    uint32_t rxLen = 0U;
    assert(adminCh.canRead());
    assert(adminCh.readFrame(&rxOut, sizeof(rxOut), &rxLen));
    assert(rxLen == sizeof(resp));
    assert(rxOut.error == kDceErrCoreSuccess && rxOut.args.version == 4U);

    // 4. Verify DCE RM RPC encoders (DCE_RM_INIT, NV0092_RG_LINE_CALLBACK, GET_SCANLINE)
    //    and async NV_VGPU_MSG_EVENT_RG_LINE_INTR decoder.
    uint8_t rpcBuf[256] = {};
    const uint32_t initLen = buildDceRmInitRpc(rpcBuf, sizeof(rpcBuf), true, 1191000000U, 0U, 0U);
    assert(initLen == sizeof(RpcMessageHeader) + sizeof(RpcDceRmInitPayload));
    const auto *hdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
    assert(hdr->headerVersion == kRpcHeaderVersionV30);
    assert(hdr->signature == kRpcSignatureValid);
    assert(hdr->function == kRpcFnDceRmInit);

    Nv0092RgLineAllocParams rgParams = {};
    rgParams.subDeviceInstance = 0U;
    rgParams.head = 0U;
    rgParams.rgLineNum = 1U;
    const uint32_t allocLen = buildGspRmAllocRpc(rpcBuf, sizeof(rpcBuf), 0xC1000001U, 0xC1000073U,
                                                 0xC1000092U, kNvClassRgLineCallback,
                                                 &rgParams, sizeof(rgParams));
    assert(allocLen == sizeof(RpcMessageHeader) + sizeof(RpcGspRmAllocHeader) + sizeof(rgParams));

    Nv2080DispSetupRgLineIntrParams rgIntr = {};
    rgIntr.head = 0U;
    rgIntr.rgLineNum = 1U;
    rgIntr.intrLine = 0xFFFFFFFFU;
    rgIntr.bEnable = 1U;
    const uint32_t rgCtrlLen = buildGspRmControlRpc(rpcBuf, sizeof(rpcBuf), 0xC1D00001U, 0xC1002080U,
                                                    kCtrlDispSetupRgLineIntr, &rgIntr, sizeof(rgIntr));
    assert(rgCtrlLen == sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader) + sizeof(rgIntr));

    Nv0073GetScanlineParams scanParams = {};
    scanParams.head = 0U;
    const uint32_t ctrlLen = buildGspRmControlRpc(rpcBuf, sizeof(rpcBuf), 0xC1000001U, 0xC1000073U,
                                                  kCtrlDispGetScanline, &scanParams, sizeof(scanParams));
    assert(ctrlLen == sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader) + sizeof(scanParams));

    // Async RG_LINE_INTR event decoding.
    std::memset(rpcBuf, 0, sizeof(rpcBuf));
    auto *evtHdr = reinterpret_cast<RpcMessageHeader *>(rpcBuf);
    evtHdr->headerVersion = kRpcHeaderVersionV30;
    evtHdr->signature = kRpcSignatureValid;
    evtHdr->function = kRpcEvtRgLineIntr;
    evtHdr->length = sizeof(RpcMessageHeader) + sizeof(RpcRgLineIntrEvent);
    auto *evtBody = reinterpret_cast<RpcRgLineIntrEvent *>(rpcBuf + sizeof(RpcMessageHeader));
    evtBody->head = 0U;
    evtBody->rgIntr = 1U;
    RpcRgLineIntrEvent parsed = {};
    assert(parseRgLineIntrEvent(rpcBuf, evtHdr->length, &parsed));
    assert(parsed.head == 0U && parsed.rgIntr == 1U);
}

void testDceScanlineVblankPll() {
    using namespace orin_dce;
    DceScanlineVblankPll pll;
    pll.reset(1080U, 60U);
    assert(pll.vactive == 1080U && pll.vtotal == 1125U);

    // Simulate 120 frames at 59.94 Hz (period = 16683 us, 1125 lines -> 14.829 us/line)
    // using the exact adaptive polling schedule of orinDispDceVblankThread!
    constexpr uint64_t kFrameUs = 16683ULL;
    constexpr uint32_t kVtotal = 1125U;
    uint64_t nowUs = 3000ULL; // Start mid-frame
    auto hwScanline = [&](uint64_t t) -> uint32_t {
        return static_cast<uint32_t>(((t % kFrameUs) * kVtotal) / kFrameUs);
    };

    pll.observe(hwScanline(nowUs), nowUs);
    uint64_t rpcCount = 1ULL;
    uint64_t vblanks = 0ULL;
    const uint64_t endUs = nowUs + 120ULL * kFrameUs;

    while (nowUs < endUs) {
        nowUs += 280ULL; // Simulate ~280 us DCE INTID 409 RPC RTT
        const uint32_t line = hwScanline(nowUs);
        const bool fired = pll.observe(line, nowUs);
        ++rpcCount;
        if (fired) ++vblanks;
        const uint32_t w = pll.nextWaitUs(line, fired);
        if (w > 2200U) {
            nowUs += ((w - 1400U) / 1000U) * 1000ULL;
        } else if (w > 500U) {
            nowUs += (w > 900U) ? 400ULL : (w - 350U);
        } else {
            nowUs += 150ULL;
        }
    }
    // Must lock 1-to-1 to all ~120 frames (zero double fires, zero drift) at <= 8 RPCs/frame.
    assert(vblanks >= 119ULL && vblanks <= 121ULL);
    assert(pll.measuredPeriodUs >= 16500U && pll.measuredPeriodUs <= 16850U);
    assert(rpcCount / vblanks <= 8ULL);

    // Verify scheduling-jitter missed-VBlank wrap recovery (active 900 -> wrapped 15).
    DceScanlineVblankPll jitter;
    jitter.reset(1080U, 60U);
    assert(!jitter.observe(900U, 10000ULL));
    assert(jitter.observe(15U, 26667ULL)); // Must detect wrap and emit VBlank once!
    assert(!jitter.observe(100U, 28000ULL));
    assert(jitter.vblankCount == 1ULL);
}

void testStage2InstMemAndNvc67ePushbuffer() {
    using namespace orin_dce;
    // 1. Verify exact Stage 2 DCE RM RPC struct layouts & offsets.
    assert(sizeof(Nv2080DispWriteInstMemParams) == 24U);
    assert(sizeof(Nv2080DispChannelPushbufferParams) == 56U);
    assert(sizeof(Nv50VaioChannelDmaAllocParams) == 40U);
    assert(sizeof(Nv50VaioChannelPioAllocParams) == 16U);
    assert(offsetof(Nv2080DispChannelPushbufferParams, physicalAddr) == 8U);
    assert(offsetof(Nv2080DispChannelPushbufferParams, limit) == 16U);
    assert(offsetof(Nv2080DispChannelPushbufferParams, valid) == 36U);
    assert(offsetof(Nv2080DispChannelPushbufferParams, pbTargetAperture) == 40U);
    assert(offsetof(Nv50VaioChannelDmaAllocParams, pControl) == 16U);
    assert(offsetof(Nv50VaioChannelDmaAllocParams, channelPBSize) == 28U);

    // 2. Verify DISP_INST_MEM hash function, ContextDMA encoding (>32-bit PA), and bind/rebind.
    static uint8_t instMem[kDispInstMemBytes];
    std::memset(instMem, 0, sizeof(instMem));
    const uint32_t hClient = 0xC1D00001U;
    const uint32_t hBoot   = 0xD000B000U;
    const uint64_t fbPhys  = 0x107EC00000ULL;
    const uint64_t fbBytes = 0x0000870000ULL;
    assert(dispInstMemWriteCtxDma(instMem, 0x2000U, fbPhys, fbBytes, false, false));
    // Verify 256B-shifted >32-bit base & limit in words[0..4]
    uint32_t words[5] = {};
    std::memcpy(words, instMem + 0x2000U, sizeof(words));
    assert(words[0] == (kNvDmaTargetPhysNvm | kNvDmaAccessReadOnly | kNvDmaKindPitch));
    assert((static_cast<uint64_t>(words[2]) << 32 | words[1]) == (fbPhys >> 8));
    assert((static_cast<uint64_t>(words[4]) << 32 | words[3]) == ((fbPhys + fbBytes - 1ULL) >> 8));

    uint32_t hashSlot = 0xFFFFFFFFU;
    assert(dispInstMemBindHash(instMem, hClient, hBoot, 0x2000U, kDispChnNumWin0, &hashSlot));
    assert(hashSlot == dispInstMemHash(hClient, hBoot, kDispChnNumWin0));
    uint32_t hEntry[2] = {};
    std::memcpy(hEntry, instMem + hashSlot * 8U, 8U);
    assert(hEntry[0] == hBoot);
    assert((hEntry[1] & 0x3FFFU) == (hClient & 0x3FFFU));
    assert(((hEntry[1] >> 14) & 0x7FFU) == (0x2000U >> 5));
    assert(((hEntry[1] >> 25) & 0x7FU) == kDispChnNumWin0);
    // Rebinding same handle overwrites in place rather than leaking hash slots.
    uint32_t hashSlot2 = 0U;
    assert(dispInstMemBindHash(instMem, hClient, hBoot, 0x2000U, kDispChnNumWin0, &hashSlot2));
    assert(hashSlot2 == hashSlot);

    // 3. Verify NVC67E pushbuffer full-flip (seeding ASSY from ARMED) + fast-flip + wrap JUMP(0).
    uint32_t pbBuf[1024] = {};
    Nvc67ePushbuffer pb;
    pb.init(pbBuf, sizeof(pbBuf));
    Nvc67eWinTemplate tpl;
    assert(!pb.encodeFullFlip(hBoot, 8190U, true, tpl)); // non-64B stride rejected
    bool wrapped = false;
    assert(pb.encodeFullFlip(hBoot, 8192U, true, tpl, true, &wrapped));
    assert(!wrapped);
    assert(pb.putBytes == 216U); // 27 methods * 2 dwords * 4B
    assert(pbBuf[0] == ((1U << 18) | kNvc67eSetCtxDmaSem));
    assert(pbBuf[1] == 0U);
    assert(pbBuf[16] == ((1U << 18) | kNvc67eSetSize));
    assert(pbBuf[17] == ((1080U << 16) | 1920U));
    assert(pbBuf[52] == ((1U << 18) | kNvc67eUpdate));
    assert(pbBuf[53] == 1U); // NVC67E_UPDATE_RELEASE_ELV_TRUE

    // Fast flip after ASSY seeded (8 methods = 64 B).
    pb.init(pbBuf, sizeof(pbBuf));
    assert(pb.encodeFlip(hBoot, 8192U, true, kNvc67eFmtA8R8G8B8, true, &wrapped));
    assert(!wrapped && pb.putBytes == 64U);
    assert(pbBuf[0] == ((1U << 18) | kNvc67eSetPresentControl));
    assert(pbBuf[1] == 1U);
    assert(pbBuf[6] == ((1U << 18) | kNvc67eSetCtxDmaIso0));
    assert(pbBuf[7] == hBoot);
    assert(pbBuf[14] == ((1U << 18) | kNvc67eUpdate));
    assert(pbBuf[15] == 1U);

    // Fill until ring wraps and confirm JUMP(0) = 0x20000000 is emitted.
    bool sawWrap = false;
    for (int i = 0; i < 100; ++i) {
        bool w = false;
        assert(pb.encodeFlip(hBoot, 8192U, true, kNvc67eFmtA8R8G8B8, true, &w));
        if (w) {
            sawWrap = true;
            break;
        }
    }
    assert(sawWrap);
    assert(pb.putBytes == 64U);

    // Fast flip with NVC67E hardware LOADV completion notifier (10 methods = 80 B).
    pb.init(pbBuf, sizeof(pbBuf));
    const uint32_t hNotif = 0xD000B002U;
    assert(pb.encodeFlip(hBoot, 8192U, true, kNvc67eFmtA8R8G8B8, true, &wrapped, hNotif, 12U));
    assert(!wrapped && pb.putBytes == 80U);
    assert(pbBuf[14] == ((1U << 18) | kNvc67eSetCtxDmaNotif));
    assert(pbBuf[15] == hNotif);
    assert(pbBuf[16] == ((1U << 18) | kNvc67eSetNotifControl));
    assert(pbBuf[17] == (12U << kNvDispNotifCtrlOffShift));
    assert(pbBuf[18] == ((1U << 18) | kNvc67eUpdate));
    assert(pbBuf[19] == 1U);

    // 4. Verify WinLineVblankPll LOADV-phase-locked crossing across wrap boundaries.
    WinLineVblankPll wpll;
    wpll.reset(1125U, 44U, 60U);
    assert(!wpll.observe(30U, 1000ULL));
    assert(!wpll.observe(43U, 1200ULL));
    assert(wpll.observe(44U, 1215ULL)); // crossed targetLine=44
    assert(!wpll.observe(45U, 1230ULL));
    assert(!wpll.observe(900U, 14000ULL));
    assert(!wpll.observe(1124U, 17300ULL));
    assert(!wpll.observe(20U, 17600ULL));
    assert(wpll.observe(46U, 17882ULL)); // second frame ~16667 us later
    assert(wpll.vblankCount == 2ULL);
    assert(wpll.measuredPeriodUs >= 16600U && wpll.measuredPeriodUs <= 16700U);

    // Trigger near line 0 wrap boundary (e.g. targetLine = 3).
    wpll.reset(1125U, 3U, 60U);
    assert(!wpll.observe(1100U, 1000ULL));
    assert(!wpll.observe(2U, 1400ULL));
    assert(wpll.observe(4U, 1430ULL));
    assert(!wpll.observe(500U, 8800ULL));
    assert(!wpll.observe(1120U, 17900ULL));
    assert(wpll.observe(3U, 18097ULL));
    assert(wpll.vblankCount == 2ULL);
}

// Helper to replay an NVC67E/NVC67D/NVC67B pushbuffer packet into a flat method->dword register map.
std::unordered_map<uint32_t, uint32_t> decodePushbufferMethods(const uint32_t *words, uint32_t putBytes) {
    std::unordered_map<uint32_t, uint32_t> out;
    const uint32_t nWords = putBytes >> 2;
    uint32_t i = 0U;
    while (i < nWords) {
        const uint32_t hdr = words[i++];
        assert((hdr >> 29) == 0U); // METHOD opcode
        const uint32_t count = (hdr >> 18) & 0x3FFU;
        const uint32_t baseOff = hdr & 0xFFFCU;
        assert(i + count <= nWords);
        for (uint32_t k = 0U; k < count; ++k) {
            out[baseOff + k * 4U] = words[i++];
        }
    }
    return out;
}

void testPhase4MultiLayerYuvAndCoreActivation() {
    using namespace orin_dce;

    // 1. Verify NVC67B UDISP offsets & channel numbers (0xA0000 + w*0x1000, CHN_NUM = 33+w).
    static_assert(udispWinImmAssy(0U) == 0xA0000U);
    static_assert(udispWinImmArmed(0U) == 0xA0800U);
    static_assert(udispWinImmAssy(3U) == 0xA3000U);
    static_assert(dispChnNumWin(0U) == 1U && dispChnNumWin(3U) == 4U);
    static_assert(dispChnNumWinImm(0U) == 33U && dispChnNumWinImm(3U) == 36U);
    static_assert(eyeAndPlaneToCtxDmaIdx(0U, 0U) == 0U);
    static_assert(eyeAndPlaneToCtxDmaIdx(0U, 1U) == 2U); // Quirk #2: Plane 1 UV -> ISO(2)/OFFSET(2)!
    static_assert(kWinParamsNv12 == 0x00080038U);        // Quirk #3: Bug 1640117 SWAP_UV
    static_assert(kWinParamsP010 == 0x00080058U);

    // 2. Verify pure-integer FP16 LUT generator & 32 KiB resident LUT layout.
    static_assert(unorm10ToFp16Bits(0U) == 0x0000U);
    static_assert(unorm10ToFp16Bits(1U) == 0x1400U);    // 2^-10
    static_assert(unorm10ToFp16Bits(512U) == 0x3800U);  // 0.5
    static_assert(unorm10ToFp16Bits(1023U) == 0x3BFEU); // 1023/1024
    static_assert(unorm10ToFp16Bits(1024U) == 0x3C00U); // 1.0

    std::vector<uint8_t> lutBuf(kLutTotalBytes, 0xAAU);
    buildAllDisplayLuts(lutBuf.data());
    const auto *ilut = reinterpret_cast<const uint16_t *>(lutBuf.data() + kLutOffIlutIdentity + 32U);
    assert(ilut[0 * 4 + 0] == 0x0000U && ilut[0 * 4 + 3] == 0x0000U);
    assert(ilut[512 * 4 + 1] == 0x3800U);
    assert(ilut[1023 * 4 + 2] == 0x3BFEU);
    assert(ilut[1024 * 4 + 0] == 0x3BFEU); // Entry 1024 duplicates 1023 per nvkms
    // Verify PQ EOTF VSS header packs 64 x 3-bit segment log2 sizes (first two are 6,6 -> 0b110_110 = 0x36).
    uint64_t pqVss0 = 0ULL;
    std::memcpy(&pqVss0, lutBuf.data() + kLutOffIlutPqEotf, sizeof(pqVss0));
    assert((pqVss0 & 0x3FULL) == ((6ULL << 3) | 6ULL));
    const auto *pqEnt = reinterpret_cast<const uint16_t *>(lutBuf.data() + kLutOffIlutPqEotf + 32U);
    assert(pqEnt[506 * 4 + 0] == 0x57D1U && pqEnt[507 * 4 + 0] == 0x57D1U);
    const auto *olut = reinterpret_cast<const uint16_t *>(lutBuf.data() + kLutOffOlutIdentity + 32U);
    assert(olut[0] == 0U && olut[1023 * 4 + 0] == static_cast<uint16_t>(1023U << 6) &&
           olut[1024 * 4 + 0] == static_cast<uint16_t>(1023U << 6));

    // 3. Verify Quirk #1: Per-window DISP_INST_MEM multi-channel binding never overwrites another window/client!
    std::vector<uint8_t> instMem(kDispInstMemBytes, 0U);
    const uint32_t clients[2] = {0xC1D00001U, 0U};
    for (uint32_t slot = 0U; slot < kScanoutSlots; ++slot) {
        const uint32_t hCtx = 0xD0001000U + slot;
        const uint32_t instOff = 0x2060U + slot * kDispCtxDmaStrideBytes;
        assert(dispInstMemWriteCtxDma(instMem.data(), instOff, 0x80000000ULL + slot * 0x02000000ULL, 0x800000ULL));
        for (uint32_t w = 0U; w < kOverlayWindows; ++w) {
            for (uint32_t cli : clients) {
                assert(dispInstMemBindHash(instMem.data(), cli, hCtx, instOff, dispChnNumWin(w)));
            }
        }
    }
    // Verify EVERY single (client, slotHandle, dispChnNumWin(w)) triple is independently discoverable by linear probe!
    for (uint32_t slot = 0U; slot < kScanoutSlots; ++slot) {
        const uint32_t hCtx = 0xD0001000U + slot;
        const uint32_t instOff = 0x2060U + slot * kDispCtxDmaStrideBytes;
        for (uint32_t w = 0U; w < kOverlayWindows; ++w) {
            const uint32_t chn = dispChnNumWin(w);
            for (uint32_t cli : clients) {
                const uint32_t start = dispInstMemHash(cli, hCtx, chn) & (kDispHashEntries - 1U);
                const uint32_t wantCtx = dispInstMemHashContext(cli, instOff, chn);
                bool found = false;
                for (uint32_t p = 0U; p < kDispHashEntries; ++p) {
                    uint32_t cur[2] = {};
                    std::memcpy(cur, instMem.data() + ((start + p) & (kDispHashEntries - 1U)) * 8U, 8U);
                    assert(cur[0] != 0U); // Must find before hitting an empty slot!
                    if (cur[0] == hCtx && cur[1] == wantCtx) {
                        found = true;
                        break;
                    }
                }
                assert(found);
            }
        }
    }

    // 4. Verify Quirk #4: NVC67B screen destination (dx, dy) + interlock packet.
    uint32_t immWords[64] = {};
    Nvc67ePushbuffer immPb;
    immPb.init(immWords, sizeof(immWords));
    assert(immPb.encodeWinImmPointOut(-16, 140, true /*interlockWithWin*/, true /*releaseElv*/));
    auto immMap = decodePushbufferMethods(immWords, immPb.putBytes);
    assert(immMap[kWinImmMethSetPointOut0] == ((140U << 16) | static_cast<uint16_t>(int16_t(-16))));
    assert(immMap[kWinImmMethUpdate] == (kWinImmUpdateReleaseElv | kWinImmUpdateInterlockWin));

    // 5. Verify Quirks #2, #3, #5: Scaled 4K P010 HDR/BT.2020 video on win0 + Premult-Alpha BGRA UI on win2.
    uint32_t winWords[1024] = {};
    Nvc67ePushbuffer winPb;
    winPb.init(winWords, sizeof(winWords));
    Nvc67eMultiWinConfig p010 = {};
    p010.winIdx            = 0U;
    p010.hCtxDmaIso        = 0xD0001003U;
    p010.isYuv420          = true;
    p010.tenBit            = true;
    p010.fullRange         = false;
    p010.usePqIlut         = true;
    p010.opaqueBlend       = true;
    p010.useTaps5          = true;  // 3840->1920 (2x) or >2x with 5-tap
    p010.enableScalingCsc  = true;
    p010.yuvMatrix         = 2020U;
    p010.params            = kWinParamsP010;
    p010.surfWidth         = 3840U;
    p010.surfHeight        = 2160U;
    p010.sx                = 0U;
    p010.sy                = 0U;
    p010.sw                = 3840U;
    p010.sh                = 2160U;
    p010.dw                = 1920U;
    p010.dh                = 1080U;
    p010.pitch0Bytes       = 7680U;      // 3840 * 2B (64B aligned)
    p010.pitch1Bytes       = 7680U;
    p010.offset0Bytes      = 0x000100U;  // 256B aligned Y base
    p010.offset1Bytes      = 0xFD2100U;  // 256B aligned UV base
    p010.hIlutCtx          = 0xD000B011U;
    p010.interlockWithImm  = true;
    p010.winInterlockMask  = 0x5U;       // win0 + win2
    assert(encodeNvc67eMultiLayerWindow(winPb, p010));

    auto m0 = decodePushbufferMethods(winWords, winPb.putBytes);
    assert(m0[kWinMethSetParams] == 0x00080058U);
    assert(m0[winMethSetPlanarStor(0U)] == (7680U >> 6));
    assert(m0[winMethSetPlanarStor(1U)] == (7680U >> 6));
    assert(m0[winMethSetPlanarStor(2U)] == 0U);
    // Stereo dual-plane ContextDMA & Offset indexing: Y -> 0, UV -> 2, unused 1,3,4,5 -> 0!
    assert(m0[winMethSetCtxDmaIso(0U)] == 0xD0001003U);
    assert(m0[winMethSetCtxDmaIso(1U)] == 0U);
    assert(m0[winMethSetCtxDmaIso(2U)] == 0xD0001003U);
    assert(m0[winMethSetCtxDmaIso(3U)] == 0U && m0[winMethSetCtxDmaIso(4U)] == 0U && m0[winMethSetCtxDmaIso(5U)] == 0U);
    assert(m0[winMethSetOffset(0U)] == (0x000100U >> 8));
    assert(m0[winMethSetOffset(1U)] == 0U);
    assert(m0[winMethSetOffset(2U)] == (0xFD2100U >> 8));
    assert(m0[kWinMethSetSizeIn] == ((2160U << 16) | 3840U));
    assert(m0[kWinMethSetSizeOut] == ((1080U << 16) | 1920U));
    assert(m0[kWinMethSetInputScaler] == kWinScalerTaps5HV);
    assert(m0[kWinMethSetFmtCoeffC00] == kFmtBt2020Limited.coeff[0]);
    assert(m0[kWinMethSetIlutControl] == kIlutCtrlSegmentedPq512);
    assert(m0[kWinMethSetCtxDmaIlut] == 0xD000B011U);
    assert(m0[kWinMethSetCsc00Control] == 1U && m0[kWinMethSetCsc0LutCtrl] == kWinCscLutEnableInterp);
    assert(m0[kWinMethSetCsc10Control] == 1U && m0[kWinMethSetCsc1LutCtrl] == kWinCscLutEnableInterp);
    assert(m0[kWinMethSetCompControl] == (40U << 4)); // DEPTH=40, BYPASS=0
    assert(m0[kWinMethSetCompAlpha] == 0U);           // K1=0 for OPAQUE per nvkms-evo3.c:4691
    assert(m0[kWinMethSetCompFactor] == kWinCompFactorOpaque);
    assert(m0.count(kWinMethSetScanDir) == 0U);       // omitted when supportsHvFlip=false
    assert(m0.count(kWinMethSetCtxDmaTmoLut) == 0U);  // omitted when tmoPresent=false
    assert(m0[kWinMethSetWinInterlock] == 0x5U);
    assert(m0[kWinMethUpdate] == (kWinUpdateReleaseElv | kWinUpdateInterlockWinImm));

    // Cut-down SoC window (no TMO, no CSC0/CSC1, no HV_FLIP): MUST omit all unavailable block methods!
    Nvc67eMultiWinConfig cutWin = {};
    cutWin.winIdx          = 1U;
    cutWin.hCtxDmaIso      = 0xD0001005U;
    cutWin.opaqueBlend     = false;
    cutWin.params          = kWinFmtA8R8G8B8;
    cutWin.surfWidth       = 1920U;
    cutWin.surfHeight      = 1080U;
    cutWin.sw              = 1920U;
    cutWin.sh              = 1080U;
    cutWin.dw              = 1920U;
    cutWin.dh              = 1080U;
    cutWin.pitch0Bytes     = 7680U;
    cutWin.hIlutCtx        = 0xD000B010U;
    cutWin.supportsHvFlip  = false;
    cutWin.csc0Present     = false;
    cutWin.cscLutsPresent  = false;
    cutWin.csc10Present    = false;
    cutWin.csc11Present    = false;
    cutWin.tmoPresent      = false;
    winPb.init(winWords, sizeof(winWords));
    assert(encodeNvc67eMultiLayerWindow(winPb, cutWin));
    auto mCut = decodePushbufferMethods(winWords, winPb.putBytes);
    assert(mCut.count(kWinMethSetScanDir) == 0U);
    assert(mCut.count(kWinMethSetCtxDmaTmoLut) == 0U);
    assert(mCut.count(kWinMethSetOffsetTmoLut) == 0U);
    assert(mCut.count(kWinMethSetCsc00Control) == 0U);
    assert(mCut.count(kWinMethSetCsc0LutCtrl) == 0U);
    assert(mCut.count(kWinMethSetCsc01Control) == 0U);
    assert(mCut.count(kWinMethSetCsc10Control) == 0U);
    assert(mCut.count(kWinMethSetCsc1LutCtrl) == 0U);
    assert(mCut.count(kWinMethSetCsc11Control) == 0U);
    assert(mCut[kWinMethSetCompAlpha] == 255U);
    assert(mCut[kWinMethSetCompFactor] == 0x00000712U); // MATCH=PREMULT_ALPHA, NO_MATCH=OPAQUE

    // Full-featured window with HV_FLIP + TMO_PRESENT enabled emits both methods cleanly.
    Nvc67eMultiWinConfig fullWin = cutWin;
    fullWin.supportsHvFlip = true;
    fullWin.tmoPresent     = true;
    winPb.init(winWords, sizeof(winWords));
    assert(encodeNvc67eMultiLayerWindow(winPb, fullWin));
    auto mFull = decodePushbufferMethods(winWords, winPb.putBytes);
    assert(mFull.count(kWinMethSetScanDir) == 1U && mFull[kWinMethSetScanDir] == 0U);
    assert(mFull.count(kWinMethSetCtxDmaTmoLut) == 1U && mFull[kWinMethSetCtxDmaTmoLut] == 0U);
    assert(mFull.count(kWinMethSetOffsetTmoLut) == 1U && mFull[kWinMethSetOffsetTmoLut] == 0U);

    // Reject unaligned UV offset (not 256B aligned), non-64B UV pitch, or odd YUV crop.
    Nvc67eMultiWinConfig badYuv = p010;
    badYuv.offset1Bytes = 0xFD2080U; // 128B aligned, NOT 256B aligned!
    winPb.init(winWords, sizeof(winWords));
    assert(!encodeNvc67eMultiLayerWindow(winPb, badYuv));
    badYuv = p010;
    badYuv.pitch1Bytes = 7696U; // not 64B aligned
    assert(!encodeNvc67eMultiLayerWindow(winPb, badYuv));
    badYuv = p010;
    badYuv.sx = 1U; // odd YUV420 crop
    assert(!encodeNvc67eMultiLayerWindow(winPb, badYuv));

    // Upper BGRA UI overlay on win2: DEPTH=20, PREMULT_ALPHA, Identity SDR ILUT, CSC0/1 disabled.
    Nvc67eMultiWinConfig ui = {};
    ui.winIdx       = 2U;
    ui.hCtxDmaIso   = 0xD0001007U;
    ui.opaqueBlend  = false;
    ui.params       = kWinFmtA8R8G8B8;
    ui.surfWidth    = 1920U;
    ui.surfHeight   = 1080U;
    ui.sw           = 1920U;
    ui.sh           = 1080U;
    ui.dw           = 1920U;
    ui.dh           = 1080U;
    ui.pitch0Bytes  = 7680U;
    ui.hIlutCtx     = 0xD000B010U;
    winPb.init(winWords, sizeof(winWords));
    assert(encodeNvc67eMultiLayerWindow(winPb, ui));
    auto m2 = decodePushbufferMethods(winWords, winPb.putBytes);
    assert(m2[kWinMethSetCompControl] == (20U << 4)); // 40 - 2*10 = 20
    assert(m2[kWinMethSetCompAlpha] == 255U);
    assert(m2[kWinMethSetCompFactor] == kWinCompFactorPremultAlpha);
    assert(m2[kWinMethSetIlutControl] == kLutCtrlDirect10Identity);
    assert(m2[kWinMethSetCsc00Control] == 0U && m2[kWinMethSetCsc11Control] == 0U);

    // 6. Verify clean window disable zeroes all 6 CTX_DMA_ISO & OFFSET registers and respects SoC caps.
    winPb.init(winWords, sizeof(winWords));
    assert(winPb.encodeWindowDisable(0x1U, 0xD000B002U, 8U));
    auto mDis = decodePushbufferMethods(winWords, winPb.putBytes);
    assert(mDis.count(kWinMethSetScanDir) == 0U);
    assert(mDis.count(kWinMethSetCtxDmaTmoLut) == 0U);
    for (uint32_t idx = 0U; idx < 6U; ++idx) {
        assert(mDis.count(winMethSetCtxDmaIso(idx)) == 1U && mDis[winMethSetCtxDmaIso(idx)] == 0U);
        assert(mDis.count(winMethSetOffset(idx)) == 1U && mDis[winMethSetOffset(idx)] == 0U);
    }
    winPb.init(winWords, sizeof(winWords));
    assert(winPb.encodeWindowDisable(0x1U, 0xD000B002U, 8U, nullptr, true /*supportsHvFlip*/, true /*tmoPresent*/));
    auto mDisFull = decodePushbufferMethods(winWords, winPb.putBytes);
    assert(mDisFull.count(kWinMethSetScanDir) == 1U && mDisFull[kWinMethSetScanDir] == 0U);
    assert(mDisFull.count(kWinMethSetCtxDmaTmoLut) == 1U && mDisFull[kWinMethSetCtxDmaTmoLut] == 0U);

    // 7. Verify Safe Non-Modeset NVC67D Core Activation preserves UEFI SOR/raster & strips stale handles.
    FakeMmio disp;
    const uint32_t h0 = coreHeadBase(0U);
    disp.regs[kUdispCoreArmed + coreSorBase(0U) + 0x00U] = 0x80000001U; // UEFI SOR0 owner=HEAD0
    disp.regs[kUdispCoreArmed + h0 + 0x064U] = (1125U << 16) | 2200U;   // UEFI HEAD0 raster size
    disp.regs[kUdispCoreArmed + h0 + kCoreHeadCtxDmaCursor0Off] = 0x45560099U; // stale UEFI cursor handle!
    disp.regs[kUdispCoreArmed + h0 + kCoreHeadCtrlCursorOff] = (1U << 31) | 0x5U; // cursor ENABLE bit 31 set
    disp.regs[kUdispCoreArmed + h0 + kCoreHeadCtxDmaCrcOff] = 0x455600AAU;     // stale UEFI CRC handle!
    disp.regs[kUdispCoreArmed + coreWinSetUsageBounds(0U)] = 2048U;

    uint32_t coreWords[1024] = {};
    Nvc67ePushbuffer corePb;
    corePb.init(coreWords, sizeof(coreWords));
    PrecompWinCaps caps[3] = {
        {true, true, true, true, true, true, false, 4U, 4U, 4096U, 4096U},
        {true, true, true, true, true, true, false, 4U, 4U, 4096U, 4096U},
        {true, true, true, true, true, true, false, 4U, 4U, 4096U, 4096U},
    };
    assert(encodeNvc67dCoreActivation(corePb, makeOps(&disp), 0U /*activeHead*/, 1920U,
                                      3U /*numActiveWins*/, 0x3FU /*6 HW windows*/,
                                      caps, 0xD000B012U /*hOlutCtx*/, 0x1U /*interlock win0*/));
    auto mCore = decodePushbufferMethods(coreWords, corePb.putBytes);
    assert(mCore[coreSorBase(0U) + 0x00U] == 0x80000001U);
    assert(mCore[h0 + 0x064U] == ((1125U << 16) | 2200U));
    assert(mCore.count(h0 + kCoreHeadCtxDmaCursor0Off) == 0U); // stripped!
    assert(mCore.count(h0 + kCoreHeadCtxDmaCrcOff) == 0U);     // stripped!
    assert((mCore[h0 + kCoreHeadCtrlCursorOff] & (1U << 31)) == 0U); // cursor ENABLE cleared!
    assert(mCore[h0 + kCoreHeadOlutControlOff] == kLutCtrlDirect10IdentityInterp);
    assert(mCore[h0 + kCoreHeadCtxDmaOlutOff] == 0xD000B012U);
    assert(mCore[h0 + kCoreHeadOcsc0ControlOff] == 0U);
    assert(mCore.count(h0 + kCoreHeadOcsc0CoeffC00Off) == 0U); // Tegra234 OCSC0_PRESENT=0: never emit 0x2244..0x2270!
    // Windows 0..2 owned by HEAD0 (0), Windows 3..5 explicitly set to OWNER_NONE (0xF)!
    assert(mCore[coreWinSetControl(0U)] == 0U);
    assert(mCore[coreWinSetControl(1U)] == 0U);
    assert(mCore[coreWinSetControl(2U)] == 0U);
    assert(mCore[coreWinSetControl(3U)] == kCoreWinOwnerNone);
    assert(mCore[coreWinSetControl(4U)] == kCoreWinOwnerNone);
    assert(mCore[coreWinSetControl(5U)] == kCoreWinOwnerNone);
    assert(mCore[coreWinSetFmtBounds(2U)] == kCoreWinFmtBoundsOverlay);
    assert(mCore[coreWinSetMaxInputScale(2U)] == kCoreWinMaxScale4x);
    assert(mCore[kCoreMethSetWinInterlock] == 0x1U);
    assert(mCore[kCoreMethUpdate] == 1U);

    // 8. Verify Two-Step Decoupled Core Activation (Error Code 37 & BYPASS<->OLUT hardware rules)
    //    + Tegra234 DCE RM SET_IMP_INIT_INFO / GET_VALID_HEAD_WINDOW_ASSIGNMENT / MODESET event ABIs!
    static_assert(sizeof(Nv2080DispSetImpInitInfoParams) == 492U, "SET_IMP_INIT_INFO size");
    static_assert(sizeof(Nv0073GetValidHeadWinAssignParams) == 36U, "GET_VALID_HEAD_WINDOW_ASSIGNMENT size");
    static_assert(sizeof(RpcDisplayModesetEvent) == 12U, "RpcDisplayModesetEvent size");

    // Step 1A: non-interlocked window assignment (e.g. non-contiguous {0, 2, 4} = 0x15) with Core notifier
    //          (NOTIFY_ENABLE bit 12 set!), OLUT=0 & OCSC0=0 while win0 is still in BYPASS=ENABLE!
    PrecompWinCaps hwCaps[8] = {};
    for (uint32_t i = 0U; i < 6U; ++i) {
        hwCaps[i] = {true, true, true, true, true, true, false, 4U, 4U, 4096U, 4096U};
    }
    disp.regs[kUdispCoreArmed + coreWinSetControl(1U)] = 1U; // win1 owned by HEAD1 -> must be preserved!
    disp.regs[kUdispCoreArmed + coreWinSetFmtBounds(1U)] = 0x4U;
    disp.regs[kUdispCoreArmed + coreWinSetUsageBounds(1U)] = 1920U;
    corePb.init(coreWords, sizeof(coreWords));
    assert(encodeNvc67dCoreWindowSetup(corePb, makeOps(&disp), 0U /*activeHead*/, 1920U,
                                       0x15U /*win0, win2, win4*/, 0x3FU, hwCaps,
                                       0xD000B002U /*hNotifCtx*/, 12U /*notifOff16B*/));
    auto mS1 = decodePushbufferMethods(coreWords, corePb.putBytes);
    assert(mS1[kCoreMethSetCtxDmaNotif] == 0xD000B002U);
    assert(mS1[kCoreMethSetNotifControl] == (kCoreNotifCtrlNotifyEnable | (12U << kCoreNotifCtrlOffShift)));
    assert((mS1[h0 + kCoreHeadUsageBoundsOff] & kCoreHeadUsageOlutAllowed) != 0U);
    assert(mS1[h0 + kCoreHeadOcsc0ControlOff] == 0U);
    assert(mS1[h0 + kCoreHeadCtxDmaOlutOff] == 0U);
    assert(mS1[coreWinSetControl(0U)] == 0U);
    assert(mS1[coreWinSetControl(1U)] == 1U); // HEAD1 window preserved untouched!
    assert(mS1[coreWinSetControl(2U)] == 0U);
    assert(mS1[coreWinSetControl(3U)] == kCoreWinOwnerNone);
    assert(mS1[coreWinSetControl(4U)] == 0U);
    assert(mS1[coreWinSetControl(5U)] == kCoreWinOwnerNone);
    assert(mS1[kCoreMethSetWinInterlock] == 0U); // MUST be 0 when changing window owners!
    assert(mS1[kCoreMethUpdate] == 1U);

    // Attempting to steal win1 (owned by HEAD1) onto HEAD0 must be rejected (Hardware Rule #1).
    corePb.init(coreWords, sizeof(coreWords));
    assert(!encodeNvc67dCoreWindowSetup(corePb, makeOps(&disp), 0U, 1920U, 0x03U /*win0+win1*/, 0x3FU, hwCaps));

    // Step 1B: atomic postcomp interpolated DIRECT10 Identity OLUT activation interlocked with win0
    //          (OCSC0 kept disabled with zero 0x2244..0x2270 writes; Core notifier disarmed per WAR 1945716).
    corePb.init(coreWords, sizeof(coreWords));
    assert(encodeNvc67dCorePostcompOlut(corePb, makeOps(&disp), 0U, 0xD000B012U, 0x1U /*win0*/, 0xFF102030U));
    auto mS2 = decodePushbufferMethods(coreWords, corePb.putBytes);
    assert(mS2[kCoreMethSetCtxDmaNotif] == 0U);
    assert(mS2[kCoreMethSetNotifControl] == 0U);
    assert(mS2[h0 + kCoreHeadCtxDmaOlutOff] == 0xD000B012U);
    assert(mS2[h0 + kCoreHeadOlutControlOff] == kLutCtrlDirect10IdentityInterp);
    assert(mS2[h0 + kCoreHeadOcsc0ControlOff] == 0U);
    assert(mS2.count(h0 + kCoreHeadOcsc0CoeffC00Off) == 0U);
    assert(mS2[kCoreMethSetWinInterlock] == 0x1U);
    assert(mS2[kCoreMethUpdate] == 1U);

    // Verify PostcompHeadCaps reader & NVC370_CTRL_CMD_GET_CHANNEL_INFO RPC ABI.
    static_assert(kCtrlDispGetChannelInfo == 0xC3700104U, "GET_CHANNEL_INFO cmd");
    static_assert(sizeof(NvC370GetChannelInfoParams) == 20U, "GET_CHANNEL_INFO size");
    disp.regs[regFeSwPostcompHeadHdrCapA(0U)] = 0x00000210U; // OCSC0_PRESENT=0 (Tegra234 Orin)
    disp.regs[regFeSwPostcompHeadHdrCapB(0U)] = kPostcompCapBOlutDirect | kPostcompCapBOlutSfcLoad;
    const PostcompHeadCaps hc0 = readPostcompHeadCaps(makeOps(&disp), 0U, 0x3U);
    assert(hc0.usable && !hc0.ocsc0Present && hc0.olutDirect && hc0.olutSfcLoad);
    NvC370GetChannelInfoParams chnInfo = {};
    chnInfo.channelClass = kNvClassCoreC67D;
    chnInfo.channelInstance = 0U;
    uint8_t chnRpc[128] = {};
    const uint32_t chnRpcLen = buildGspRmControlRpc(chnRpc, sizeof(chnRpc), 0xC1D00001U, 0xC100C670U,
                                                    kCtrlDispGetChannelInfo, &chnInfo, sizeof(chnInfo));
    assert(chnRpcLen == sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader) + 20U);

    // Verify RpcDisplayModesetEvent parser & SET_IMP_INIT_INFO RPC builder.
    uint8_t rpcBuf[1024] = {};
    Nv2080DispSetImpInitInfoParams imp = {};
    imp.numDramChannels = kTegra234OrinDramChannels;
    const uint32_t impRpcLen = buildGspRmControlRpc(rpcBuf, sizeof(rpcBuf), 0xC1D00001U, 0xC1002080U,
                                                    kCtrlDispSetImpInitInfo, &imp, sizeof(imp));
    assert(impRpcLen == sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader) + 492U);

    uint8_t evtBuf[64] = {};
    auto *eh = reinterpret_cast<RpcMessageHeader *>(evtBuf);
    eh->signature = kRpcSignatureValid;
    eh->function  = kRpcEvtDisplayModeset;
    eh->length    = sizeof(RpcMessageHeader) + sizeof(RpcDisplayModesetEvent);
    auto *ep = reinterpret_cast<RpcDisplayModesetEvent *>(evtBuf + sizeof(RpcMessageHeader));
    ep->bModesetStart = 1U;
    ep->minRequiredIsoBandwidthKbps = 995328U;
    ep->minRequiredFloorBandwidthKbps = 2400000U;
    RpcDisplayModesetEvent parsedMs = {};
    assert(parseDisplayModesetEvent(evtBuf, eh->length, &parsedMs));
    assert(parsedMs.bModesetStart == 1U &&
           parsedMs.minRequiredIsoBandwidthKbps == 995328U &&
           parsedMs.minRequiredFloorBandwidthKbps == 2400000U);
}

} // namespace

int main() {
    testRegisterOffsets();
    testReadOnlyProbeAndActiveHead();
    testDceSafeEventSelectionAndIrq();
    testRgDpcaPhaseTracker();
    testSmmuIsoInspectAndStage1Table();
    testC67eFlipAndC67aCursorEncoders();
    testDceHspIvcAndRmRpcProtocol();
    testDceScanlineVblankPll();
    testStage2InstMemAndNvc67ePushbuffer();
    testPhase4MultiLayerYuvAndCoreActivation();
    std::printf("test_display_nvdisplay: ALL 10 SUITES PASS\n");
    return 0;
}
