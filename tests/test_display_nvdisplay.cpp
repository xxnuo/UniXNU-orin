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

    // Build 4-slot Stage-1 L3 leaves for a 4-page scattered surface.
    const uint64_t pages[4] = {0x100000000ULL, 0x100010000ULL, 0x200040000ULL, 0x1035E00000ULL};
    std::vector<uint64_t> l3(kScanoutSlotMaxPages, 0xDEADBEEFULL);
    const uint32_t iova = buildSmmuIsoSlotLeaves(2U, pages, 4U, l3.data(), static_cast<uint32_t>(l3.size()));
    assert(iova == scanoutSlotIova(2U));
    assert(iova == 0x82000000U);
    assert(l3[0] == (0x100000000ULL | kSmmuIsoPtePageRoNc));
    assert(l3[3] == (0x1035E00000ULL | kSmmuIsoPtePageRoNc));
    assert(l3[4] == 0ULL); // Trailing leaves cleared

    // Misaligned page or out-of-range PA (>40-bit) must be rejected.
    const uint64_t badAlign[1] = {0x100000100ULL};
    assert(buildSmmuIsoSlotLeaves(0U, badAlign, 1U, l3.data(), static_cast<uint32_t>(l3.size())) == 0U);
    const uint64_t badHigh[1] = {1ULL << 41};
    assert(buildSmmuIsoSlotLeaves(0U, badHigh, 1U, l3.data(), static_cast<uint32_t>(l3.size())) == 0U);
    assert(buildSmmuIsoSlotLeaves(kScanoutSlots, pages, 4U, l3.data(), static_cast<uint32_t>(l3.size())) == 0U);

    // Build 3-level (39-bit VA, 4K granule) Stage-1 skeleton with 0x1035E00000 boot FB identity map.
    static uint64_t l1[512], l2Slots[512], l2Boot[512], l3All[kScanoutSlots * kScanoutSlotMaxPages];
    assert(smmuPageSize(kSmmuIdr1PageSize64k) == 0x10000U);
    assert(smmuCbOffset(kSmmuIdr1PageSize64k | (2U << kSmmuIdr1NumPageNdxShift), 0U) == (8U * 0x10000U));
    assert(buildSmmuIsoS1Tables(l1, l2Slots, 0x120001000ULL, l2Boot, 0x120002000ULL,
                                l3All, 0x120010000ULL, 0x1035E00000ULL, 0x870000ULL));
    assert(l1[2] == (0x120001000ULL | kSmmuIsoPteTable));
    assert(l1[64] == (0x120002000ULL | kSmmuIsoPteTable));
    // 0x1035E00000..0x1036670000 spans 5 x 2 MiB blocks starting at L2 index 0x1AF.
    assert(l2Boot[0x1AF] == (0x1035E00000ULL | kSmmuIsoBlockRoNc));
    assert(l2Boot[0x1B3] == (0x1036600000ULL | kSmmuIsoBlockRoNc));
    assert(l2Boot[0x1B4] == 0ULL);
    // Slot 2 starts at L2 index 16 -> l3All[16 * 512]
    assert(l2Slots[16] == ((0x120010000ULL + 16ULL * 4096ULL) | kSmmuIsoPteTable));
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
    std::printf("test_display_nvdisplay: ALL 9 SUITES PASS\n");
    return 0;
}
