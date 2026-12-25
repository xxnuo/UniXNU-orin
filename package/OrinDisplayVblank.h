// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tegra234 NVDisplay Hardware VBlank (GIC SPI 416 / INTID 448) + RG_DPCA
// Scanline-Locked Phase Fallback + Read-Only Stage-2 Readiness Telemetry
// for Jetson AGX Orin 64G (macos-27.3-26C5035r).
//
// Boot-args (all safe with zero-regression fb-gpu=1 fallback):
//   orin-hw-vblank=0  (default 0) Disable NVDisplay HW probe & VBlank (SW timer).
//   orin-hw-vblank=1  Auto: GIC SPI 416 HW IRQ, auto-fallback to RG_DPCA
//                     scanline-locked phase if SPI 416 is silent after 350 ms.
//   orin-hw-vblank=2  Force GIC SPI 416 HW IRQ only (25 ms GopFramebuffer watchdog).
//   orin-hw-vblank=3  Force RG_DPCA hardware scanline-locked mode (100% RO MMIO).
//   orin-hw-vblank=4  Probe-only: run safe read-only probe mask and exit (no IRQ/timer).
//   orin-hw-vblank=5  DCE R5 HSP/IVC (GIC SPI 377 / INTID 409) real hardware VBlank via
//                     NV0092_RG_LINE_CALLBACK -> NV_VGPU_MSG_EVENT_RG_LINE_INTR (0x1007).
//   orin-hw-vblank-probe=<mask>  Bitmask: 1=SMMU+DCE, 2=FE_SW(0x30000), 4=UDISP(0x78000/0x80000/0xC8008/0xE0000)
//                                (default 0x7 = 100% T234D CCPLEX-safe; 0x10=RG_DPCA, 0x20=RM_INTR opt-in only).
//   orin-hw-vblank-evt=0..3      Event bit preference (0=auto, 1=VBLANK, 2=LAST_DATA, 3=RG_LINE_B).
//   orin-disp-flip=0             (default 0) Stage 2 zero-copy page flip kill switch.
//   orin-disp-smmu=0             (default 0) Opt-in smmu_iso (0x10000000) Stage-1 page
//                                table for scattered IOSurface zero-copy scanout (requires
//                                orin-disp-flip=1; identity-maps boot GOP PA first and
//                                auto-rolls back on any SMMU GFSR/CB FSR fault).
//   orin-disp-flush=0            (default 0) Re-enable per-flip flush_dcache64 inside
//                                stage2BackendPresent (skipped on dma-coherent Tegra234).
//
// Included by OrinLegacyDisplayProbe.cpp so zero build-script changes are required.
#pragma once

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#include "OrinDisplayRegs.h"
#include "OrinDisplayDce.h"
#if __has_include("../../drivers/GopFramebuffer/NativeDpuBackend.h")
#include "../../drivers/GopFramebuffer/NativeDpuBackend.h"
#elif __has_include("../../UniXNU/drivers/GopFramebuffer/NativeDpuBackend.h")
#include "../../UniXNU/drivers/GopFramebuffer/NativeDpuBackend.h"
#else
#include "NativeDpuBackend.h"
#endif

extern "C" void flush_dcache64(addr64_t addr, unsigned count, int phys);

extern "C" IOReturn armcpu_spi_attach(
    uint32_t intid,
    bool edge,
    void (*handler)(void *),
    void *context,
    uint32_t *readback,
    uint64_t *router);

extern "C" {
volatile uint32_t orin_disp_vblank_mode = 0;   // 0=off, 1=spi416-irq, 2=rg-dpca-locked, 3=dce-scanline-pll
volatile uint32_t orin_disp_active_head = 0xFFFFFFFFU;
volatile uint32_t orin_disp_vblank_evt_bit = 0;
volatile uint64_t orin_disp_vblank_irqs = 0;
volatile uint64_t orin_disp_vblank_callbacks = 0;
volatile uint64_t orin_disp_vblank_dpca_ticks = 0;
volatile uint64_t orin_disp_vblank_last_abs = 0;
volatile uint32_t orin_disp_last_dpca = 0;
volatile uint32_t orin_disp_smmu_iso_s2cr = 0xFFFFFFFFU;
volatile uint32_t orin_disp_core_status = 0;
volatile uint32_t orin_disp_vblank_reg_calls = 0;
volatile uint32_t orin_disp_vblank_arm_on = 0;
volatile uint32_t orin_disp_vblank_arm_off = 0;
volatile uint32_t orin_disp_vblank_armed_now = 0;
volatile uint64_t orin_disp_stage2_flips = 0;
volatile uint64_t orin_disp_stage2_noncontig = 0;
volatile uint32_t orin_disp_stage2_smmu = 0;
}

namespace orin_disp_drv {

using namespace orin_disp;

struct MmioRegion {
    IOMemoryMap *map = nullptr;
    volatile uint8_t *base = nullptr;
    size_t bytes = 0U;

    bool mapRange(uint64_t phys, uint64_t size) {
        if (map) return true;
        IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
        if (!mem) return false;
        map = mem->map(kIOMapInhibitCache);
        mem->release();
        if (!map || !map->getVirtualAddress()) {
            OSSafeReleaseNULL(map);
            return false;
        }
        base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
        bytes = static_cast<size_t>(map->getLength());
        return true;
    }

    void unmap() {
        base = nullptr;
        bytes = 0U;
        OSSafeReleaseNULL(map);
    }
};

static uint32_t mmioRead32(void *ctx, uint32_t off) {
    auto *r = static_cast<MmioRegion *>(ctx);
    if (!r || !r->base || off > r->bytes - 4U) return 0xFFFFFFFFU;
    return *reinterpret_cast<volatile uint32_t *>(r->base + off);
}

static void mmioWrite32(void *ctx, uint32_t off, uint32_t val) {
    auto *r = static_cast<MmioRegion *>(ctx);
    if (!r || !r->base || off > r->bytes - 4U) return;
    *reinterpret_cast<volatile uint32_t *>(r->base + off) = val;
}

static void mmioBarrier(void *) {
    __asm__ volatile("dsb sy" ::: "memory");
}

static void dmaCleanPoC(const void *ptr, size_t bytes) {
    if (!ptr || bytes == 0U) return;
    uint64_t p = reinterpret_cast<uint64_t>(ptr) & ~static_cast<uint64_t>(63ULL);
    const uint64_t end = reinterpret_cast<uint64_t>(ptr) + static_cast<uint64_t>(bytes);
    __asm__ volatile("dsb ishst" ::: "memory");
    for (; p < end; p += 64ULL) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void dmaCleanInvPoC(void *ptr, size_t bytes) {
    if (!ptr || bytes == 0U) return;
    uint64_t p = reinterpret_cast<uint64_t>(ptr) & ~static_cast<uint64_t>(63ULL);
    const uint64_t end = reinterpret_cast<uint64_t>(ptr) + static_cast<uint64_t>(bytes);
    __asm__ volatile("dsb ish" ::: "memory");
    for (; p < end; p += 64ULL) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static void mmioDelayUs(void *, uint32_t us) {
    IODelay(us);
}

static uint64_t nowUs() {
    uint64_t ns = 0ULL;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000ULL;
}

struct OrinDisplayState {
    MmioRegion dispMmio;
    MmioRegion smmuIsoMmio;
    MmioRegion smmuNisoMmio;
    MmioRegion dceSsMmio;
    MmioRegion dceHspMmio;

    // DCE R5 HSP/IVC/RM-RPC state (used when orin-hw-vblank=5)
    IOBufferMemoryDescriptor *dceIvcDesc = nullptr;
    uint8_t *dceIvcVirt = nullptr;
    uint64_t dceIvcPhys = 0ULL;
    IOBufferMemoryDescriptor *dceLogDesc = nullptr;
    uint8_t *dceLogVirt = nullptr;
    uint64_t dceLogPhys = 0ULL;
    uint32_t dceLogBytes = 0U;
    orin_dce::TegraIvcChannel dceAdminCh;
    orin_dce::TegraIvcChannel dceDispRmCh;
    orin_dce::TegraIvcChannel dceRmNotifyCh;
    volatile uint32_t dceMboxAck[8] = {};
    volatile uint32_t dceMboxValid[8] = {};
    volatile uint64_t dceHspIrqCount = 0ULL;
    uint32_t dceRmClient = 0U;
    uint32_t dceRmDevice = 0xC1000080U;
    uint32_t dceRmSubdevice = 0xC1002080U;
    uint32_t dceRmDispCommon = 0xC1000073U;
    uint32_t dceRmRgLineCb = 0xC1000092U;
    uint32_t dceActiveHead = 0U;
    uint8_t dceEvtBuf[512] = {};
    uint8_t dceRpcBuf[4096] = {};
    orin_dce::DceScanlineVblankPll dceVblankPll;
    orin_dce::WinLineVblankPll winLineVblankPll;
    uint32_t stage2LoadvLine = 16U;
    uint32_t stage2VblankLine = 21U; // Right after LOADV (~line 16), inside VBP (lines 5..40)
    uint32_t stage2VfpStartLine = 1121U; // From HEAD0 RASTER_BLANK_START_Y + 1
    uint32_t stage2ActiveStartLine = 41U; // From HEAD0 RASTER_BLANK_END_Y + 1
    uint32_t stage2ElvSafeLine = 540U;    // Safe pre-ELV cutoff (UEFI ELV is ~line 590)
    bool stage2LoadvLineMeasured = false;
    bool stage2VblankImmReady = false;    // Proven at boot: BEGIN_MODE_IMMEDIATE completes <500us in VBlank
    volatile uint32_t pendingImmFlip = 0U;
    uint32_t pendingImmCtx = 0U;
    uint32_t pendingImmStride = 0U;
    uint32_t pendingImmFormat = orin_dce::kNvc67eFmtA8R8G8B8;
    uint64_t pendingImmSubmitUs = 0ULL;
    uint32_t pendingImmSubmitLine = 0U;
    uint64_t stage2ImmFlips = 0ULL;
    bool dceVblankActive = false;
    bool dceWorkerStarted = false;
    bool dceAlwaysTrack = false;

    // Stage 2: NVC67E zero-copy page flip + NVC67A hardware cursor PIO state
    uint32_t flipMode = 0U;        // orin-disp-flip: 0=off, 1=live zero-copy, 2=self-flip probe only
    uint32_t cursorMode = 0U;      // orin-hw-cursor: 0=off, 1=allocate & enable NVC67A cursor PIO
    uint32_t smmuMode = 0U;        // orin-disp-smmu: 0=off (contig bypass), 1=opt-in smmu_iso S1
    bool stage2SmmuActive = false;
    uint32_t smmuSlot = 0xFFFFFFFFU;
    uint32_t smmuCb = 0xFFFFFFFFU;
    uint32_t smmuCbOff = 0U;
    uint16_t smmuAsid = 0x0101U;
    uint32_t smmuOrigScr0 = 0U;
    uint32_t smmuOrigSmr = 0U;
    uint32_t smmuOrigS2cr = 0U;
    bool mcSidProgrammed = false;
    uint32_t mcSidOrigR0 = 0x7FU;
    uint32_t mcSidOrigR1 = 0x7FU;
    IOBufferMemoryDescriptor *smmuL0Desc = nullptr;
    IOBufferMemoryDescriptor *smmuL1Desc = nullptr;
    IOBufferMemoryDescriptor *smmuL2SlotsDesc = nullptr;
    IOBufferMemoryDescriptor *smmuL2BootDesc = nullptr;
    IOBufferMemoryDescriptor *smmuL3Desc = nullptr;
    uint64_t *smmuL0Virt = nullptr;
    uint64_t *smmuL1Virt = nullptr;
    uint64_t *smmuL2SlotsVirt = nullptr;
    uint64_t *smmuL2BootVirt = nullptr;
    uint64_t *smmuL3Virt = nullptr;
    uint64_t smmuL0Phys = 0ULL;
    uint64_t smmuL1Phys = 0ULL;
    uint64_t smmuL2SlotsPhys = 0ULL;
    uint64_t smmuL2BootPhys = 0ULL;
    uint64_t smmuL3Phys = 0ULL;
    uint64_t bootFbPhys = 0ULL;
    uint64_t bootFbBytes = 0ULL;
    uint64_t bootFbStride = 0ULL;
    IOBufferMemoryDescriptor *dispInstDesc = nullptr;
    uint8_t *dispInstVirt = nullptr;
    uint64_t dispInstPhys = 0ULL;
    IOBufferMemoryDescriptor *win0PbDesc = nullptr;
    uint8_t *win0PbVirt = nullptr;
    uint64_t win0PbPhys = 0ULL;
    IOBufferMemoryDescriptor *win0NotifDesc = nullptr;
    uint8_t *win0NotifVirt = nullptr;
    uint64_t win0NotifPhys = 0ULL;
    uint32_t win0NotifSeq = 0U;
    uint32_t win0Mpi = 1U;
    uint32_t lastPresentedNotifSlot = 0U;
    bool win0NotifReady = false;
    bool win0NotifActive = false;
    IOBufferMemoryDescriptor *corePbDesc = nullptr;
    uint8_t *corePbVirt = nullptr;
    uint64_t corePbPhys = 0ULL;
    orin_dce::Nvc67ePushbuffer win0Pb;
    orin_dce::Nvc67eWinTemplate win0Tpl;
    bool win0AssySeeded = false;
    uint32_t dceRmDisplay = 0xC100C670U;
    uint32_t dceRmCore = 0xC100C67DU;
    uint32_t dceRmWin0 = 0xC100C67EU;
    uint32_t dceRmCurs0 = 0xC100C67AU;
    uint32_t lastPresentedCtx = 0U;
    uint32_t lastPresentedPrevCtx = 0U;
    uint32_t lastPresentedPut = 0U;
    uint64_t lastPresentedAtUs = 0ULL;
    uint64_t lastPresentedVblank = 0ULL;
    bool lastPresentedArmed = false;
    uint64_t lastPresentedArmedVb = 0ULL;
    volatile uint32_t lastPresentedLatched = 1U;
    uint32_t lastPresentedSubmitLine = 0U;
    uint32_t lastPresentedLatchLine = 0U;
    uint64_t latchTotalUs = 0ULL;
    uint64_t latchSamples = 0ULL;
    uint64_t latchMinUs = UINT64_MAX;
    uint64_t latchMaxUs = 0ULL;
    uint64_t latchLateCount = 0ULL;
    uint64_t prevFlipSubmitUs = 0ULL;
    uint64_t activeFlipDtSumUs = 0ULL;
    uint64_t activeFlipSamples = 0ULL;
    uint64_t flushTotalUs = 0ULL;
    uint64_t flushSamples = 0ULL;
    bool stage2Win0Ready = false;
    bool stage2FlipActive = false;
    bool stage2CursorReady = false;
    struct ScanoutSlot {
        uint64_t physBase = 0ULL;
        uint64_t sizeBytes = 0ULL;
        uint32_t ctxHandle = 0U;
        uint32_t instOff = 0U;
        bool valid = false;
    };
    ScanoutSlot scanoutSlots[4] = {};
    NativeDpuBackendOps backendOps = {};

    VblankController vb;
    RgDpcaPhaseTracker dpcaTracker;
    DisplayProbeSnapshot probeSnap = {};
    SmmuSidReport smmuIsoRep = {};
    SmmuSidReport smmuNisoRep = {};
    SmmuSidReport smmuDceRep = {};
    uint32_t dceHspIe1 = 0xFFFFFFFFU;
    uint32_t dceHspIr  = 0xFFFFFFFFU;
    uint32_t dceHspSm0 = 0xFFFFFFFFU;
    uint32_t dceHspSm4 = 0xFFFFFFFFU;
    uint32_t dceHspSm6 = 0xFFFFFFFFU;
    uint32_t dceHspSm7 = 0xFFFFFFFFU;

    void (*callback)(void *) = nullptr;
    void *callbackCtx = nullptr;

    uint32_t bootMode = 0U; // orin-hw-vblank boot-arg (default 0=off; 1=auto, 2=irq, 3=rg-dpca, 4=probe-only)
    uint32_t width = 1920U;
    uint32_t height = 1080U;
    uint32_t hz = 60U;

    bool probed = false;
    bool hwReady = false;
    bool irqAttached = false;
    bool dpcaWorkerStarted = false;
    volatile uint32_t armed = 0U;
    volatile uint32_t dpcaActive = 0U;
    volatile uint64_t armedAtUs = 0ULL;
};

static OrinDisplayState gOrinDisp;

static void orinDispSpiIsr(void *ctx) {
    auto *st = static_cast<OrinDisplayState *>(ctx);
    if (!st || !st->hwReady) return;
    const uint64_t ts = mach_absolute_time();
    if (!st->vb.handleIrq(ts)) {
        if (st->vb.irqCount == 0ULL && st->vb.spuriousCount >= 16ULL) {
            st->vb.arm(false);
            st->irqAttached = false;
        }
        return;
    }

    __atomic_store_n(&orin_disp_vblank_last_abs, ts, __ATOMIC_RELEASE);
    __atomic_store_n(&orin_disp_vblank_irqs, st->vb.irqCount, __ATOMIC_RELAXED);
    __atomic_store_n(&orin_disp_last_dpca, st->vb.lastDpca, __ATOMIC_RELAXED);
    if (__atomic_load_n(&orin_disp_vblank_mode, __ATOMIC_RELAXED) != 1U) {
        __atomic_store_n(&orin_disp_vblank_mode, 1U, __ATOMIC_RELEASE);
    }

    auto cb = __atomic_load_n(&st->callback, __ATOMIC_ACQUIRE);
    void *cbCtx = __atomic_load_n(&st->callbackCtx, __ATOMIC_ACQUIRE);
    if (cb && __atomic_load_n(&st->armed, __ATOMIC_ACQUIRE) != 0U) {
        cb(cbCtx);
    }
}

// Background supervisor / RG_DPCA hardware-phase-locked thread:
// - In mode 1 (auto): sleeps 400 ms after arm; if SPI 416 fired, exits immediately
//   (zero runtime overhead!). If SPI 416 never fired while RG_DPCA is advancing,
//   disarms SPI 416 and drives WindowServer locked to exact hardware RG_DPCA wrap.
// - In mode 3 (rg-dpca): runs hardware RG_DPCA phase-locked loop directly.
static void orinDispDpcaThread(void *arg, wait_result_t) {
    auto *st = static_cast<OrinDisplayState *>(arg);
    if (!st || !st->hwReady) return;

    if (st->bootMode == 1U) {
        // Wait for armed state + 400 ms grace period for GIC SPI 416 IRQ.
        for (uint32_t waitMs = 0U; waitMs < 15000U; waitMs += 50U) {
            if (__atomic_load_n(&orin_disp_vblank_irqs, __ATOMIC_ACQUIRE) > 0ULL) {
                IOLog("orin-disp: GIC SPI 416 (INTID %u) HW VBlank active (irqs=%llu, mode=irq)\n",
                      kNvdisplayIntid,
                      static_cast<unsigned long long>(__atomic_load_n(&orin_disp_vblank_irqs, __ATOMIC_RELAXED)));
                return;
            }
            const uint64_t armTs = __atomic_load_n(&st->armedAtUs, __ATOMIC_ACQUIRE);
            if (__atomic_load_n(&st->armed, __ATOMIC_ACQUIRE) != 0U && armTs != 0ULL &&
                (nowUs() - armTs) >= 350000ULL) {
                break;
            }
            IOSleep(50);
        }
        if (__atomic_load_n(&orin_disp_vblank_irqs, __ATOMIC_ACQUIRE) > 0ULL) {
            return;
        }
        // Verify RG_DPCA is actually moving before engaging scanline-locked fallback.
        const uint32_t head = static_cast<uint32_t>(st->probeSnap.activeHead);
        const uint32_t d0 = mmioRead32(&st->dispMmio, regRgDpca(head));
        IODelay(250);
        const uint32_t d1 = mmioRead32(&st->dispMmio, regRgDpca(head));
        if (d0 == d1 || d0 == 0xFFFFFFFFU) {
            IOLog("orin-disp: SPI 416 silent and RG_DPCA static (0x%08x); leaving SW timer watchdog\n", d0);
            return;
        }
        st->vb.arm(false);
        __atomic_store_n(&st->dpcaActive, 1U, __ATOMIC_RELEASE);
        __atomic_store_n(&orin_disp_vblank_mode, 2U, __ATOMIC_RELEASE);
        IOLog("orin-disp: SPI 416 silent after 350ms (evt=0x%x); switching to RG_DPCA HW phase-lock (head=%u dpca=0x%08x->0x%08x)\n",
              st->vb.eventBit, head, d0, d1);
    } else if (st->bootMode == 3U) {
        __atomic_store_n(&st->dpcaActive, 1U, __ATOMIC_RELEASE);
        __atomic_store_n(&orin_disp_vblank_mode, 2U, __ATOMIC_RELEASE);
    } else {
        return;
    }

    const uint32_t head = static_cast<uint32_t>(st->probeSnap.activeHead);
    st->dpcaTracker.reset(st->height, st->hz);
    uint32_t prevDpca = mmioRead32(&st->dispMmio, regRgDpca(head));
    st->dpcaTracker.observe(prevDpca, nowUs());

    for (;;) {
        if (__atomic_load_n(&st->armed, __ATOMIC_ACQUIRE) == 0U) {
            IOSleep(10);
            continue;
        }
        const uint32_t curDpca = mmioRead32(&st->dispMmio, regRgDpca(head));
        const uint64_t curAbs = mach_absolute_time();
        const uint64_t curUs = nowUs();
        if (st->dpcaTracker.observe(curDpca, curUs)) {
            __atomic_store_n(&orin_disp_vblank_last_abs, curAbs, __ATOMIC_RELEASE);
            __atomic_store_n(&orin_disp_last_dpca, curDpca, __ATOMIC_RELAXED);
            __atomic_fetch_add(&orin_disp_vblank_dpca_ticks, 1ULL, __ATOMIC_RELAXED);
            auto cb = __atomic_load_n(&st->callback, __ATOMIC_ACQUIRE);
            void *cbCtx = __atomic_load_n(&st->callbackCtx, __ATOMIC_ACQUIRE);
            if (cb) cb(cbCtx);
            // Sleep ~85% of a frame, then fine-sync to the exact FRM_CNT wrap.
            const uint32_t periodUs = st->dpcaTracker.measuredPeriodUs
                ? st->dpcaTracker.measuredPeriodUs : st->dpcaTracker.nominalPeriodUs;
            const uint32_t sleepMs = (periodUs > 2500U) ? ((periodUs - 2000U) / 1000U) : 1U;
            IOSleep(sleepMs);
        } else {
            const uint32_t estUs = st->dpcaTracker.estimateNextVblankUs(curDpca);
            if (estUs > 2500U) {
                IOSleep((estUs - 1500U) / 1000U);
            } else {
                // Fine-sync within 250 us of hardware VBlank edge.
                IODelay(estUs > 400U ? 250U : 100U);
            }
        }
    }
}

static void logProbeDiagnostics(const OrinDisplayState &st, uint64_t fbPhys, uint64_t fbBytes,
                                uint64_t fbStride, uint32_t dceSs0, uint32_t probeMask) {
    const DisplayProbeSnapshot &s = st.probeSnap;
    IOLog("orin-disp: probe mask=0x%x valid=%u activeHead=%d swCap=0x%08x/0x%08x fb=0x%llx+%llx(rb=%llu)\n",
          probeMask,
          s.valid ? 1U : 0U,
          static_cast<int>(s.activeHead),
          s.swSysCap, s.swSysCapB,
          static_cast<unsigned long long>(fbPhys),
          static_cast<unsigned long long>(fbBytes),
          static_cast<unsigned long long>(fbStride));
    IOLog("orin-disp:   udisp core=0x%08x win0(put=%x get=%x sz=0x%08x par=0x%08x pln=0x%08x ctx=0x%08x off=0x%08x) cursFree=%u sf=0x%08x\n",
          s.coreArmed0, s.win0Put, s.win0Get,
          s.win0ArmedSize, s.win0ArmedParams, s.win0ArmedPlanar,
          s.win0ArmedCtxDma, s.win0ArmedOffset,
          s.curs0Free, s.sfUser0);
    IOLog("orin-disp:   dce hsp ss0=0x%08x ie1=0x%08x ir=0x%08x sm0=0x%08x sm4=0x%08x sm6=0x%08x sm7=0x%08x\n",
          dceSs0, st.dceHspIe1, st.dceHspIr,
          st.dceHspSm0, st.dceHspSm4, st.dceHspSm6, st.dceHspSm7);
    for (uint32_t h = 0U; h < kMaxHeads; ++h) {
        const HeadSnapshot &hs = s.heads[h];
        if (!hs.exists) continue;
        IOLog("orin-disp:   head%u mov=%u dpca=0x%08x->0x%08x loadv=%u rmStat=0x%x\n",
              h, hs.moving ? 1U : 0U,
              hs.dpca0, hs.dpca1, hs.loadvCounter, hs.rmIntrStat);
    }
    IOLog("orin-disp:   smmu_iso(0x10000000 sid=0x%x): valid=%u pd=%u exid=%u match=%u(slot=%d type=%u smr=0x%08x s2cr=0x%08x gfsr=0x%08x)\n",
          kSidIsoNvdisplay,
          st.smmuIsoRep.valid ? 1U : 0U, st.smmuIsoRep.clientPdBypass ? 1U : 0U,
          st.smmuIsoRep.exidsActive ? 1U : 0U, st.smmuIsoRep.sidMatched ? 1U : 0U,
          static_cast<int>(st.smmuIsoRep.matchedSlot), st.smmuIsoRep.s2crType,
          st.smmuIsoRep.matchedSmr, st.smmuIsoRep.matchedS2cr, st.smmuIsoRep.gfsr);
    IOLog("orin-disp:   smmu_niso0(0x12000000 sid=0x%x): valid=%u pd=%u exid=%u match=%u(slot=%d type=%u smr=0x%08x s2cr=0x%08x) dce_sid=0x%x(match=%u slot=%d type=%u s2cr=0x%08x)\n",
          kSidNisoNvdisplay,
          st.smmuNisoRep.valid ? 1U : 0U, st.smmuNisoRep.clientPdBypass ? 1U : 0U,
          st.smmuNisoRep.exidsActive ? 1U : 0U, st.smmuNisoRep.sidMatched ? 1U : 0U,
          static_cast<int>(st.smmuNisoRep.matchedSlot), st.smmuNisoRep.s2crType,
          st.smmuNisoRep.matchedSmr, st.smmuNisoRep.matchedS2cr,
          kSidDce,
          st.smmuDceRep.sidMatched ? 1U : 0U, static_cast<int>(st.smmuDceRep.matchedSlot),
          st.smmuDceRep.s2crType, st.smmuDceRep.matchedS2cr);
}

static void startDpcaWorkerIfNeeded(OrinDisplayState &st) {
    if (st.dpcaWorkerStarted || (st.bootMode != 1U && st.bootMode != 3U)) return;
    st.dpcaWorkerStarted = true;
    thread_t thr = THREAD_NULL;
    if (kernel_thread_start(orinDispDpcaThread, &st, &thr) == KERN_SUCCESS && thr != THREAD_NULL) {
        thread_deallocate(thr);
    } else {
        st.dpcaWorkerStarted = false;
        IOLog("orin-disp: failed to start RG_DPCA fallback worker\n");
    }
}

// ---------------------------------------------------------------------------
// DCE R5 HSP/IVC/RM-RPC Live Hardware VBlank Engine (orin-hw-vblank=5)
// Runs over dce@0d800000 HSP (GIC SPI 377 = INTID 409) with 0 CBB risk.
// ---------------------------------------------------------------------------
static inline void dceFlushChTx(const orin_dce::TegraIvcChannel &ch) {
    const uint32_t qBytes = static_cast<uint32_t>(sizeof(orin_dce::TegraIvcHeader)) + ch.nframes * ch.frameSz;
    dmaCleanPoC(const_cast<const uint8_t *>(ch.txBase), qBytes);
    dmaCleanPoC(const_cast<const uint8_t *>(ch.rxBase), sizeof(orin_dce::TegraIvcHeader));
}

static inline void dceInvChRx(const orin_dce::TegraIvcChannel &ch) {
    const uint32_t qBytes = static_cast<uint32_t>(sizeof(orin_dce::TegraIvcHeader)) + ch.nframes * ch.frameSz;
    dmaCleanInvPoC(const_cast<uint8_t *>(ch.rxBase), qBytes);
    dmaCleanInvPoC(const_cast<uint8_t *>(ch.txBase), sizeof(orin_dce::TegraIvcHeader));
}

static inline void dceDrainRmNotify(OrinDisplayState *st, uint64_t ts) {
    uint32_t evtLen = 0U;
    dceInvChRx(st->dceRmNotifyCh);
    while (st->dceRmNotifyCh.readFrame(st->dceEvtBuf, sizeof(st->dceEvtBuf), &evtLen)) {
        dceFlushChTx(st->dceRmNotifyCh);
        orin_dce::RpcRgLineIntrEvent ev = {};
        if (orin_dce::parseRgLineIntrEvent(st->dceEvtBuf, evtLen, &ev)) {
            __atomic_store_n(&orin_disp_vblank_last_abs, ts, __ATOMIC_RELEASE);
            const uint64_t n = __atomic_fetch_add(&orin_disp_vblank_irqs, 1ULL, __ATOMIC_RELAXED) + 1ULL;
            __atomic_store_n(&orin_disp_last_dpca, (ev.head << 16) | (ev.rgIntr & 0xFFFFU), __ATOMIC_RELAXED);
            if (__atomic_load_n(&orin_disp_vblank_mode, __ATOMIC_RELAXED) != 3U) {
                __atomic_store_n(&orin_disp_vblank_mode, 3U, __ATOMIC_RELEASE);
            }
            if (n == 1ULL) {
                IOLog("orin-disp: DCE R5 HW VBlank FIRST IRQ! head=%u rgIntr=%u (INTID %u)\n",
                      ev.head, ev.rgIntr, orin_dce::kDceIntidCcplex);
            }
            auto cb = __atomic_load_n(&st->callback, __ATOMIC_ACQUIRE);
            void *cbCtx = __atomic_load_n(&st->callbackCtx, __ATOMIC_ACQUIRE);
            if (cb && __atomic_load_n(&st->armed, __ATOMIC_ACQUIRE) != 0U) {
                cb(cbCtx);
            }
        }
    }
}

static void orinDceHspIsr(void *ctx) {
    auto *st = static_cast<OrinDisplayState *>(ctx);
    if (!st || !st->dceHspMmio.base) return;
    __atomic_fetch_add(&st->dceHspIrqCount, 1ULL, __ATOMIC_RELAXED);

    const uint32_t ie = mmioRead32(&st->dceHspMmio, orin_dce::hspIntIeOff(orin_dce::kDceCcplexHspIeIdx));
    const uint32_t ir = mmioRead32(&st->dceHspMmio, orin_dce::kHspIntIrOff);
    const uint32_t src = ie & ir;

    static constexpr uint32_t kRxMboxes[4] = {
        orin_dce::kMboxFromDceRm,
        orin_dce::kMboxFromDceRmEvent,
        orin_dce::kMboxFromDceAdmin,
        orin_dce::kMboxIrq,
    };
    const uint64_t ts = mach_absolute_time();
    for (uint32_t idx = 0U; idx < 4U; ++idx) {
        const uint32_t mb = kRxMboxes[idx];
        if ((src & ((1U << mb) << orin_dce::kHspMboxFullShift)) == 0U) continue;
        const uint32_t val = mmioRead32(&st->dceHspMmio, orin_dce::hspSmOff(mb));
        mmioWrite32(&st->dceHspMmio, orin_dce::hspSmOff(mb), 0U);
        mmioBarrier(nullptr);
        __atomic_store_n(&st->dceMboxAck[mb], val, __ATOMIC_RELEASE);
        __atomic_store_n(&st->dceMboxValid[mb], 1U, __ATOMIC_RELEASE);
        if (mb == orin_dce::kMboxFromDceRmEvent && st->dceVblankActive) {
            dceDrainRmNotify(st, ts);
        }
    }
}

static void dceHspEnableRxMbox(OrinDisplayState &st, uint32_t mb) {
    mmioWrite32(&st.dceHspMmio, orin_dce::hspSmFullIeOff(mb), 1U);
    const uint32_t ie = mmioRead32(&st.dceHspMmio, orin_dce::hspIntIeOff(orin_dce::kDceCcplexHspIeIdx));
    mmioWrite32(&st.dceHspMmio, orin_dce::hspIntIeOff(orin_dce::kDceCcplexHspIeIdx),
                ie | ((1U << mb) << orin_dce::kHspMboxFullShift));
    mmioBarrier(nullptr);
}

static bool dceRingMbox(OrinDisplayState &st, uint32_t mb, uint32_t val, uint32_t timeoutMs = 200U) {
    const uint64_t deadline = nowUs() + static_cast<uint64_t>(timeoutMs) * 1000ULL;
    while ((mmioRead32(&st.dceHspMmio, orin_dce::hspSmOff(mb)) & orin_dce::kMboxTagBit) != 0U) {
        if (nowUs() >= deadline) return false;
        IODelay(20U);
    }
    mmioBarrier(nullptr);
    mmioWrite32(&st.dceHspMmio, orin_dce::hspSmOff(mb), val | orin_dce::kMboxTagBit);
    mmioBarrier(nullptr);
    return true;
}

static bool dceWaitRxMbox(OrinDisplayState &st, uint32_t mb, uint32_t *outVal, uint32_t timeoutMs = 500U) {
    const uint64_t deadline = nowUs() + static_cast<uint64_t>(timeoutMs) * 1000ULL;
    while (nowUs() < deadline) {
        if (__atomic_exchange_n(&st.dceMboxValid[mb], 0U, __ATOMIC_ACQ_REL) != 0U) {
            if (outVal) *outVal = __atomic_load_n(&st.dceMboxAck[mb], __ATOMIC_ACQUIRE);
            return true;
        }
        // Fallback poll in case GIC SPI 377 is masked during early bringup.
        const uint32_t raw = mmioRead32(&st.dceHspMmio, orin_dce::hspSmOff(mb));
        if ((raw & orin_dce::kMboxTagBit) != 0U) {
            mmioWrite32(&st.dceHspMmio, orin_dce::hspSmOff(mb), 0U);
            mmioBarrier(nullptr);
            if (outVal) *outVal = raw;
            return true;
        }
        IODelay(50U);
    }
    return false;
}

static bool dceBootCmdSync(OrinDisplayState &st, uint32_t cmdWord, uint32_t *outResp) {
    __atomic_store_n(&st.dceMboxValid[orin_dce::kMboxIrq], 0U, __ATOMIC_RELEASE);
    if (!dceRingMbox(st, orin_dce::kMboxBootCmd, cmdWord, 200U)) {
        return false;
    }
    uint32_t resp = 0U;
    if (!dceWaitRxMbox(st, orin_dce::kMboxIrq, &resp, 500U)) {
        return false;
    }
    if (outResp) *outResp = resp;
    return (resp & orin_dce::kBootCmdErrFlag) == 0U;
}

static bool dceResetIvcChannel(OrinDisplayState &st, orin_dce::TegraIvcChannel &ch,
                               uint32_t toMb, uint32_t fromMb, uint32_t timeoutMs = 500U) {
    ch.resetStart();
    dceFlushChTx(ch);
    (void)dceRingMbox(st, toMb, 0U, 100U);
    const uint64_t deadline = nowUs() + static_cast<uint64_t>(timeoutMs) * 1000ULL;
    while (nowUs() < deadline) {
        uint32_t dummy = 0U;
        (void)dceWaitRxMbox(st, fromMb, &dummy, 5U);
        dceInvChRx(ch);
        const bool est = ch.pollNotified();
        dceFlushChTx(ch);
        (void)dceRingMbox(st, toMb, 0U, 50U);
        if (est) return true;
        IODelay(100U);
    }
    return false;
}

static bool dceAdminRpc(OrinDisplayState &st, const orin_dce::DceAdminIpcCmd &req,
                        orin_dce::DceAdminIpcResp &resp, uint32_t timeoutMs = 1000U) {
    dceInvChRx(st.dceAdminCh);
    if (!st.dceAdminCh.writeFrame(&req, sizeof(req))) return false;
    dceFlushChTx(st.dceAdminCh);
    if (!dceRingMbox(st, orin_dce::kMboxToDceAdmin, 0U, 200U)) return false;

    const uint64_t deadline = nowUs() + static_cast<uint64_t>(timeoutMs) * 1000ULL;
    while (nowUs() < deadline) {
        dceInvChRx(st.dceAdminCh);
        if (st.dceAdminCh.canRead()) {
            uint32_t rxLen = 0U;
            __builtin_memset(&resp, 0, sizeof(resp));
            if (!st.dceAdminCh.readFrame(&resp, sizeof(resp), &rxLen)) return false;
            dceFlushChTx(st.dceAdminCh);
            return resp.error == orin_dce::kDceErrCoreSuccess;
        }
        uint32_t dummy = 0U;
        (void)dceWaitRxMbox(st, orin_dce::kMboxFromDceAdmin, &dummy, 10U);
    }
    return false;
}

static bool dceRmRpcSync(OrinDisplayState &st, uint8_t *buf, uint32_t txLen,
                         uint32_t maxCap, uint32_t *outRxLen, uint32_t timeoutMs = 5000U) {
    dceInvChRx(st.dceDispRmCh);
    if (!st.dceDispRmCh.synced || st.dceDispRmCh.rxHdr()->tx.state != orin_dce::kIvcStateEstab) {
        st.dceDispRmCh.pollNotified();
        dceFlushChTx(st.dceDispRmCh);
    }
    if (!st.dceDispRmCh.writeFrame(buf, txLen)) {
        IOLog("orin-disp: DISPRM writeFrame failed txSt=%u rxSt=%u txCnt=%u txRxCnt=%u\n",
              st.dceDispRmCh.txHdr()->tx.state, st.dceDispRmCh.rxHdr()->tx.state,
              st.dceDispRmCh.txHdr()->tx.count, st.dceDispRmCh.txHdr()->rx.count);
        return false;
    }
    dceFlushChTx(st.dceDispRmCh);
    if (!dceRingMbox(st, orin_dce::kMboxToDceRm, 0U, 200U)) {
        IOLog("orin-disp: DISPRM ring SM1 timeout\n");
        return false;
    }

    const uint64_t deadline = nowUs() + static_cast<uint64_t>(timeoutMs) * 1000ULL;
    while (nowUs() < deadline) {
        dceInvChRx(st.dceDispRmCh);
        if (st.dceDispRmCh.rxHdr()->tx.state != orin_dce::kIvcStateEstab) {
            st.dceDispRmCh.pollNotified();
            dceFlushChTx(st.dceDispRmCh);
            (void)dceRingMbox(st, orin_dce::kMboxToDceRm, 0U, 50U);
        }
        if (st.dceDispRmCh.canRead()) {
            uint32_t rxLen = 0U;
            if (!st.dceDispRmCh.readFrame(buf, maxCap, &rxLen)) {
                const auto *rawHdr = reinterpret_cast<const volatile uint32_t *>(
                    st.dceDispRmCh.rxBase + sizeof(orin_dce::TegraIvcHeader));
                IOLog("orin-disp: DISPRM readFrame failed rawLen=0x%08x\n", rawHdr[0]);
                dceFlushChTx(st.dceDispRmCh);
                return false;
            }
            dceFlushChTx(st.dceDispRmCh);
            if (outRxLen) *outRxLen = rxLen;
            const auto *hdr = reinterpret_cast<const orin_dce::RpcMessageHeader *>(buf);
            return rxLen >= sizeof(orin_dce::RpcMessageHeader) && hdr->rpcResult == 0U;
        }
        uint32_t dummy = 0U;
        (void)dceWaitRxMbox(st, orin_dce::kMboxFromDceRm, &dummy, 10U);
    }
    const auto *rxW = reinterpret_cast<const volatile uint32_t *>(
        st.dceDispRmCh.rxBase + sizeof(orin_dce::TegraIvcHeader));
    IOLog("orin-disp: DISPRM timeout tx(cnt=%u st=%u rxcnt=%u) rx(cnt=%u st=%u rxcnt=%u) sm0=0x%08x sm1=0x%08x sm7=0x%08x irqs=%llu rxW=0x%08x/%08x/%08x/%08x\n",
          st.dceDispRmCh.txHdr()->tx.count, st.dceDispRmCh.txHdr()->tx.state, st.dceDispRmCh.txHdr()->rx.count,
          st.dceDispRmCh.rxHdr()->tx.count, st.dceDispRmCh.rxHdr()->tx.state, st.dceDispRmCh.rxHdr()->rx.count,
          mmioRead32(&st.dceHspMmio, orin_dce::hspSmOff(orin_dce::kMboxFromDceRm)),
          mmioRead32(&st.dceHspMmio, orin_dce::hspSmOff(orin_dce::kMboxToDceRm)),
          mmioRead32(&st.dceHspMmio, orin_dce::hspSmOff(orin_dce::kMboxIrq)),
          static_cast<unsigned long long>(__atomic_load_n(&st.dceHspIrqCount, __ATOMIC_RELAXED)),
          rxW[0], rxW[1], rxW[2], rxW[3]);
    return false;
}

static void dceDumpTraceLog(OrinDisplayState &st, const char *tag) {
    if (!st.dceLogVirt || st.dceLogBytes <= sizeof(orin_dce::DceLogBufferHeader)) return;
    dmaCleanInvPoC(st.dceLogVirt, st.dceLogBytes);
    orin_dce::DceLogBufferHeader lh = {};
    __builtin_memcpy(&lh, st.dceLogVirt, sizeof(lh));
    const uint32_t ss0 = mmioRead32(&st.dceHspMmio, orin_dce::hspSsStateOff(0U));
    dceInvChRx(st.dceRmNotifyCh);
    IOLog("orin-disp: DCE_LOG[%s] ss0=0x%08x rmNotif(rxCnt=%u st=%u) logHdr(ver=%u hsz=%u fl=0x%x cbsz=%u enc=%u total=%llu)\n",
          tag, ss0,
          st.dceRmNotifyCh.rxHdr()->tx.count, st.dceRmNotifyCh.rxHdr()->tx.state,
          lh.version, lh.headerSize, lh.flag, lh.circBufSize, lh.isEncodedLog,
          static_cast<unsigned long long>(lh.totalBytesWritten));
    const uint32_t hdrSz = (lh.headerSize >= sizeof(lh) && lh.headerSize < st.dceLogBytes)
        ? lh.headerSize : static_cast<uint32_t>(sizeof(lh));
    const uint32_t avail = (lh.circBufSize > 0U && lh.circBufSize <= (st.dceLogBytes - hdrSz))
        ? lh.circBufSize : (st.dceLogBytes - hdrSz);
    if (avail == 0U || lh.totalBytesWritten == 0ULL) return;
    const uint32_t maxDump = 1200U;
    uint32_t dumpBytes = static_cast<uint32_t>(lh.totalBytesWritten < avail ? lh.totalBytesWritten : avail);
    if (dumpBytes > maxDump) dumpBytes = maxDump;
    const uint64_t startAbs = lh.totalBytesWritten - dumpBytes;
    const uint8_t *src = st.dceLogVirt + hdrSz;
    // Emit the tail in 160-char lines so IOLog never truncates.
    char line[164];
    uint32_t pos = 0U;
    while (pos < dumpBytes) {
        uint32_t n = 0U;
        while (pos < dumpBytes && n < 158U) {
            const uint8_t c = src[static_cast<uint32_t>((startAbs + pos) % avail)];
            ++pos;
            if (c == '\n') break;
            if (c >= 0x20U && c <= 0x7EU) line[n++] = static_cast<char>(c);
        }
        line[n] = '\0';
        if (n > 0U) {
            IOLog("orin-disp:   dce-r5: %s\n", line);
        }
    }
}

static bool dceReadScanline(OrinDisplayState &st, uint32_t head, uint32_t *outLine) {
    using namespace orin_dce;
    Nv0073GetScanlineParams sp = {};
    sp.head = head;
    uint32_t rxLen = 0U;
    const uint32_t rpcCap = static_cast<uint32_t>(sizeof(st.dceRpcBuf));
    const uint32_t txLen = buildGspRmControlRpc(st.dceRpcBuf, rpcCap, st.dceRmClient, st.dceRmDispCommon,
                                                kCtrlDispGetScanline, &sp, sizeof(sp));
    if (!dceRmRpcSync(st, st.dceRpcBuf, txLen, rpcCap, &rxLen, 200U)) return false;
    if (rxLen < sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader) + sizeof(sp)) return false;
    __builtin_memcpy(&sp, st.dceRpcBuf + sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader), sizeof(sp));
    if (outLine) *outLine = sp.currentScanline;
    return true;
}

static bool stage2SubmitWin0Flip(OrinDisplayState &st, uint32_t hCtxDma, uint32_t strideBytes,
                                 bool nonTearing, uint32_t format = orin_dce::kNvc67eFmtA8R8G8B8);

// Background Hardware Scanline-Locked VBlank worker (mode=5).
// When Stage2 NVC67E win0 is active and NVC67E_GET_LINE is live, locks directly to
// hardware LOADV via 50ns MMIO reads (0 DCE HSP RPCs, fires ~45us AFTER LOADV so
// hwVblankTick() -> latchTick() retires the previous buffer BEFORE vsync_notify()
// wakes WindowServer). Otherwise uses DCE R5 GET_SCANLINE RPCs (~2-3 RPCs/frame).
static void orinDispDceVblankThread(void *arg, wait_result_t) {
    auto *st = static_cast<OrinDisplayState *>(arg);
    if (!st || !st->dceVblankActive) return;

    const uint32_t head = st->dceActiveHead;
    bool useWinLine = false;
    if (st->stage2Win0Ready && st->dispMmio.base) {
        const uint32_t l0 = mmioRead32(&st->dispMmio, udispWinAssy(0U) + orin_dce::kNvc67eGetLine) & 0xFFFFU;
        IODelay(250U);
        const uint32_t l1 = mmioRead32(&st->dispMmio, udispWinAssy(0U) + orin_dce::kNvc67eGetLine) & 0xFFFFU;
        if (l0 != l1 && l0 < 16384U && l1 < 16384U) {
            useWinLine = true;
            const uint32_t vtot = st->dceVblankPll.vtotal ? st->dceVblankPll.vtotal : (st->height + 45U);
            unsigned vbLineArg = 0U;
            PE_parse_boot_argn("orin-disp-vblank-line", &vbLineArg, sizeof(vbLineArg));
            const uint32_t trigLine = (vbLineArg == 0U)
                ? ((st->stage2ActiveStartLine > 15U) ? (st->stage2ActiveStartLine - 15U) : ((st->stage2LoadvLine + 3U) % vtot))
                : (vbLineArg % vtot);
            st->stage2VblankLine = trigLine;
            st->winLineVblankPll.reset(vtot, trigLine, st->hz);
            st->winLineVblankPll.observe(l1, nowUs());
            IOLog("orin-disp: VBlank switched to direct NVC67E_GET_LINE MMIO (loadvLine=%u trigLine=%u vfp=%u actStart=%u vblankImm=%u vtotal=%u)\n",
                  st->stage2LoadvLine, trigLine, st->stage2VfpStartLine, st->stage2ActiveStartLine,
                  st->stage2VblankImmReady ? 1U : 0U, vtot);
        }
    }

    if (!useWinLine) {
        st->dceVblankPll.reset(st->height, st->hz);
        uint32_t line = 0U;
        if (dceReadScanline(*st, head, &line)) {
            st->dceVblankPll.observe(line, nowUs());
        }
    }

    uint32_t rpcErrors = 0U;
    uint32_t idleLoops = 0U;
    bool loggedIdle = false;
    for (;;) {
        const bool isArmed = (__atomic_load_n(&st->armed, __ATOMIC_ACQUIRE) != 0U);
        if (!isArmed && !st->dceAlwaysTrack) {
            if (!loggedIdle && ++idleLoops == 1250U) { // ~10s idle
                loggedIdle = true;
                IOLog("orin-disp: DCE VBlank idle 10s (armed=0 reg=%u armOn=%u armOff=%u cb=%p)\n",
                      static_cast<unsigned>(__atomic_load_n(&orin_disp_vblank_reg_calls, __ATOMIC_RELAXED)),
                      static_cast<unsigned>(__atomic_load_n(&orin_disp_vblank_arm_on, __ATOMIC_RELAXED)),
                      static_cast<unsigned>(__atomic_load_n(&orin_disp_vblank_arm_off, __ATOMIC_RELAXED)),
                      reinterpret_cast<void *>(__atomic_load_n(&st->callback, __ATOMIC_RELAXED)));
            }
            IOSleep(8);
            continue;
        }

        uint32_t curLine = 0xFFFFFFFFU;
        if (useWinLine) {
            curLine = mmioRead32(&st->dispMmio, udispWinAssy(0U) + orin_dce::kNvc67eGetLine) & 0xFFFFU;
            // If a post-ELV flip was deferred until VBlank, fire BEGIN_MODE_IMMEDIATE right inside
            // vertical blanking (VFP/VSync/early VBP, strictly before active scanout starts).
            if (st->stage2VblankImmReady &&
                __atomic_load_n(&st->pendingImmFlip, __ATOMIC_ACQUIRE) != 0U) {
                // Strictly inside dark vertical blanking (VFP/VSync/early VBP before LOADV),
                // NEVER after active scanout begins at stage2ActiveStartLine.
                const bool inSafeBlank = (curLine >= st->stage2VfpStartLine ||
                                          curLine < st->stage2LoadvLine);
                const bool overdue = (nowUs() >= st->pendingImmSubmitUs &&
                                      (nowUs() - st->pendingImmSubmitUs) > 15000ULL);
                if (inSafeBlank || overdue) {
                    const uint32_t ctxH = st->pendingImmCtx;
                    const uint32_t strd = st->pendingImmStride;
                    const uint32_t fmt  = st->pendingImmFormat;
                    const uint64_t origSubUs = st->pendingImmSubmitUs;
                    const uint32_t origSubLine = st->pendingImmSubmitLine;
                    __atomic_store_n(&st->pendingImmFlip, 0U, __ATOMIC_RELEASE);
                    if (stage2SubmitWin0Flip(*st, ctxH, strd, !inSafeBlank /*IMMEDIATE only in dark VBlank*/, fmt)) {
                        __atomic_store_n(&st->lastPresentedAtUs, origSubUs, __ATOMIC_RELEASE);
                        st->lastPresentedSubmitLine = origSubLine;
                        if (inSafeBlank) __atomic_fetch_add(&st->stage2ImmFlips, 1ULL, __ATOMIC_RELAXED);
                    }
                    curLine = mmioRead32(&st->dispMmio, udispWinAssy(0U) + orin_dce::kNvc67eGetLine) & 0xFFFFU;
                }
            }
        } else {
            if (!dceReadScanline(*st, head, &curLine)) {
                if (++rpcErrors <= 3U) {
                    IOLog("orin-disp: DCE GET_SCANLINE error #%u on head=%u\n", rpcErrors, head);
                }
                IOSleep(5);
                continue;
            }
            rpcErrors = 0U;
        }

        const uint64_t curUs = nowUs();
        const bool fired = useWinLine
            ? st->winLineVblankPll.observe(curLine, curUs)
            : st->dceVblankPll.observe(curLine, curUs);
        const uint64_t vbCount = useWinLine ? st->winLineVblankPll.vblankCount : st->dceVblankPll.vblankCount;
        __atomic_store_n(&orin_disp_last_dpca, (static_cast<uint32_t>(vbCount) << 16) | (curLine & 0xFFFFU), __ATOMIC_RELAXED);

        if (fired) {
            // Only spin-wait for the LOADV notifier if trigLine is right next to loadvLine
            // (when trigLine is post-ELV ~line 610, LOADV is ~8 ms ahead and latchTimer catches it).
            const uint32_t vtotNow = st->winLineVblankPll.vtotal ? st->winLineVblankPll.vtotal : 1125U;
            const uint32_t trigDistFromLoadv =
                (st->stage2VblankLine + vtotNow - (st->stage2LoadvLine % vtotNow)) % vtotNow;
            if (useWinLine && trigDistFromLoadv < 32U && st->win0NotifActive && st->win0NotifVirt &&
                __atomic_load_n(&st->lastPresentedLatched, __ATOMIC_ACQUIRE) == 0U) {
                const uint64_t subAt = __atomic_load_n(&st->lastPresentedAtUs, __ATOMIC_ACQUIRE);
                if (subAt != 0ULL && curUs >= subAt && (curUs - subAt) >= 400ULL) {
                    const uint64_t waitEnd = nowUs() + 500ULL;
                    while (nowUs() < waitEnd &&
                           __atomic_load_n(&st->lastPresentedLatched, __ATOMIC_ACQUIRE) == 0U) {
                        const uint32_t slot = __atomic_load_n(&st->lastPresentedNotifSlot, __ATOMIC_ACQUIRE) & 0x3FU;
                        uint8_t *slotPtr = st->win0NotifVirt + slot * 64U;
                        dmaCleanInvPoC(slotPtr, 64U);
                        const uint32_t w0 = *reinterpret_cast<const volatile uint32_t *>(slotPtr);
                        const uint32_t status = (w0 >> orin_dce::kNvDispNotifStatusShift) &
                                                orin_dce::kNvDispNotifStatusMask;
                        if (status != orin_dce::kNvDispNotifStatusNotBegun) {
                            break;
                        }
                        IODelay(20U);
                    }
                }
            }
            const uint64_t curAbs = mach_absolute_time();
            __atomic_store_n(&orin_disp_vblank_last_abs, curAbs, __ATOMIC_RELEASE);
            const uint64_t n = __atomic_fetch_add(&orin_disp_vblank_irqs, 1ULL, __ATOMIC_RELAXED) + 1ULL;
            uint64_t cbTotal = __atomic_load_n(&orin_disp_vblank_callbacks, __ATOMIC_RELAXED);
            if (isArmed || st->dceAlwaysTrack) {
                auto cb = __atomic_load_n(&st->callback, __ATOMIC_ACQUIRE);
                void *cbCtx = __atomic_load_n(&st->callbackCtx, __ATOMIC_ACQUIRE);
                if (cb) {
                    cb(cbCtx);
                    cbTotal = __atomic_fetch_add(&orin_disp_vblank_callbacks, 1ULL, __ATOMIC_RELAXED) + 1ULL;
                }
            }
            if (n == 1ULL || n == 60ULL || (n % 600ULL) == 0ULL) {
                const uint32_t perUs = useWinLine ? st->winLineVblankPll.measuredPeriodUs : st->dceVblankPll.measuredPeriodUs;
                const uint32_t vtot  = useWinLine ? st->winLineVblankPll.vtotal : st->dceVblankPll.vtotal;
                IOLog("orin-disp: %s HW VBlank LOCKED #%llu head=%u line=%u period=%uus vtotal=%u armed=%u track=%u cb=%llu hspIrqs=%llu\n",
                      useWinLine ? "WINLINE" : "DCE",
                      static_cast<unsigned long long>(n), head, curLine,
                      perUs, vtot,
                      isArmed ? 1U : 0U, st->dceAlwaysTrack ? 1U : 0U,
                      static_cast<unsigned long long>(cbTotal),
                      static_cast<unsigned long long>(__atomic_load_n(&st->dceHspIrqCount, __ATOMIC_RELAXED)));
            }
        }

        const uint32_t waitUs = useWinLine
            ? st->winLineVblankPll.nextWaitUs(curLine, fired)
            : st->dceVblankPll.nextWaitUs(curLine, fired);
        const uint32_t sleepLead = (useWinLine && st->stage2VblankImmReady) ? 2400U : 1400U;
        if (waitUs > sleepLead + 800U) {
            IOSleep((waitUs - sleepLead) / 1000U);
        } else if (waitUs > 700U) {
            IODelay(waitUs > 1100U ? 300U : (waitUs - 500U));
        } else if (useWinLine) {
            IODelay(waitUs > 180U ? 60U : 25U);
        } else {
            IODelay(150U);
        }
    }
}

static constexpr uint32_t kStage2BootCtxHandle  = 0xD000B000U;
static constexpr uint32_t kStage2BootInstOff    = 0x2020U; // 0x2000 reserved as NULL (disp_inst_mem.c:130)
static constexpr uint32_t kStage2SlotCtxBase    = 0xD0001000U;
static constexpr uint32_t kStage2SlotInstBase   = 0x2060U;
static constexpr uint32_t kStage2NotifCtxHandle = 0xD000B002U;
static constexpr uint32_t kStage2NotifInstOff   = 0x2100U;
// Contract with UniXNU/drivers/GopFramebuffer/NativeDpuBackend.h: kCapHwCursor = 1ULL << 13.
static constexpr uint64_t kOrinCapHwCursor     = 1ULL << 13;

template <typename Ops>
static inline auto stage2AssignMoveCursor(Ops *ops, bool (*fn)(int32_t, int32_t, bool), int)
    -> decltype(ops->moveCursor = fn, void()) {
    ops->moveCursor = fn;
}

template <typename Ops>
static inline void stage2AssignMoveCursor(Ops *, bool (*)(int32_t, int32_t, bool), long) {}

static bool stage2SlotFromIova(uint32_t iova, uint32_t *outSlot) {
    if ((iova & 0xFF000000U) == 0xD0000000U) {
        const uint32_t slot = (iova >> 20) & 0xFU;
        if (slot < kScanoutSlots) {
            if (outSlot) *outSlot = slot;
            return true;
        }
        return false;
    }
    if (iova >= kScanoutIovaBase && iova < kScanoutIovaBase + kScanoutSlots * kScanoutIovaSlotStride) {
        const uint32_t off = iova - kScanoutIovaBase;
        if ((off & (kScanoutIovaSlotStride - 1U)) == 0U) {
            if (outSlot) *outSlot = off / kScanoutIovaSlotStride;
            return true;
        }
    }
    return false;
}

static bool stage2BindCtxDmaBothClients(uint8_t *instMem, uint32_t hClient, uint32_t hCtxDma,
                                        uint32_t instOff, uint32_t dispChnNum) {
    if (!orin_dce::dispInstMemBindHash(instMem, hClient, hCtxDma, instOff, dispChnNum)) {
        return false;
    }
    if (hClient != 0U &&
        !orin_dce::dispInstMemBindHash(instMem, 0U, hCtxDma, instOff, dispChnNum)) {
        return false;
    }
    return true;
}

static bool stage2SmmuTlbSync(OrinDisplayState &st) {
    if (!st.smmuIsoMmio.base || st.smmuCbOff == 0U) return false;
    mmioBarrier(nullptr);
    mmioWrite32(&st.smmuIsoMmio, st.smmuCbOff + kSmmuCbTlbiall, 0U);
    mmioWrite32(&st.smmuIsoMmio, st.smmuCbOff + kSmmuCbTlbsync, 0xFFFFFFFFU);
    mmioBarrier(nullptr);
    for (uint32_t i = 0U; i < 4096U; ++i) {
        if ((mmioRead32(&st.smmuIsoMmio, st.smmuCbOff + kSmmuCbTlbstatus) & 1U) == 0U) {
            mmioBarrier(nullptr);
            return true;
        }
        IODelay(1U);
    }
    return false;
}

static void stage2SmmuRollback(OrinDisplayState &st, const char *reason) {
    if (st.mcSidProgrammed) {
        MmioRegion mcSidMmio = {};
        if (mcSidMmio.mapRange(kMcSidBase, 0x1000ULL)) {
            mmioWrite32(&mcSidMmio, kMcSidNvdisplayrOff, st.mcSidOrigR0);
            mmioWrite32(&mcSidMmio, kMcSidNvdisplayr1Off, st.mcSidOrigR1);
            mmioBarrier(nullptr);
            mcSidMmio.unmap();
        }
        st.mcSidProgrammed = false;
    }
    if (st.smmuIsoMmio.base && st.smmuSlot != 0xFFFFFFFFU) {
        mmioWrite32(&st.smmuIsoMmio, kSmmuScr0, st.smmuOrigScr0);
        mmioWrite32(&st.smmuIsoMmio, kSmmuSmrBase + st.smmuSlot * 4U, st.smmuOrigSmr);
        mmioWrite32(&st.smmuIsoMmio, kSmmuS2crBase + st.smmuSlot * 4U, st.smmuOrigS2cr);
        if (st.smmuCbOff != 0U) {
            mmioWrite32(&st.smmuIsoMmio, st.smmuCbOff + kSmmuCbSctlr, 0U);
            (void)stage2SmmuTlbSync(st);
        }
        mmioBarrier(nullptr);
    }
    st.stage2SmmuActive = false;
    __atomic_store_n(&orin_disp_stage2_smmu, 0U, __ATOMIC_RELEASE);
    IOLog("orin-disp: Stage2 smmu_iso rollback (%s)\n", reason ? reason : "error");
}

static bool allocSmmuTablePage(IOBufferMemoryDescriptor **outDesc, uint64_t **outVirt,
                               uint64_t *outPhys, size_t bytes) {
    const IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                              static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                              static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
    auto *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, opts, bytes, 0x000000FFFFFFF000ULL);
    if (!desc || desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        OSSafeReleaseNULL(desc);
        return false;
    }
    IOByteCount segLen = 0U;
    const uint64_t pa = static_cast<uint64_t>(desc->getPhysicalSegment(0U, &segLen, kIOMemoryMapperNone));
    auto *virt = static_cast<uint64_t *>(desc->getBytesNoCopy());
    if (!virt || segLen < bytes || (pa & 0xFFFULL) != 0ULL || ((pa + bytes) >> 40) != 0ULL) {
        desc->complete(kIODirectionInOut);
        desc->release();
        return false;
    }
    *outDesc = desc;
    *outVirt = virt;
    *outPhys = pa;
    return true;
}

static bool stage2SmmuGlobalTlbSync(OrinDisplayState &st) {
    if (!st.smmuIsoMmio.base) return false;
    mmioBarrier(nullptr);
    mmioWrite32(&st.smmuIsoMmio, kSmmuTlbiallnsnh, 0U);
    mmioWrite32(&st.smmuIsoMmio, kSmmuTlbgsync, 0U);
    mmioBarrier(nullptr);
    for (uint32_t i = 0U; i < 4096U; ++i) {
        if ((mmioRead32(&st.smmuIsoMmio, kSmmuTlbgstatus) & 1U) == 0U) {
            mmioBarrier(nullptr);
            return true;
        }
        IODelay(1U);
    }
    return false;
}

static bool stage2BackendPollLatched(void *ctx, uint64_t *outConfirmAbs);

static void releaseSmmuTables(OrinDisplayState &st) {
    auto freeOne = [](IOBufferMemoryDescriptor *&desc, uint64_t *&virt, uint64_t &phys) {
        if (desc) {
            desc->complete(kIODirectionInOut);
            desc->release();
            desc = nullptr;
        }
        virt = nullptr;
        phys = 0ULL;
    };
    freeOne(st.smmuL0Desc, st.smmuL0Virt, st.smmuL0Phys);
    freeOne(st.smmuL1Desc, st.smmuL1Virt, st.smmuL1Phys);
    freeOne(st.smmuL2SlotsDesc, st.smmuL2SlotsVirt, st.smmuL2SlotsPhys);
    freeOne(st.smmuL2BootDesc, st.smmuL2BootVirt, st.smmuL2BootPhys);
    freeOne(st.smmuL3Desc, st.smmuL3Virt, st.smmuL3Phys);
}

static bool initStage2SmmuIso(OrinDisplayState &st) {
    if (st.smmuMode == 0U || st.flipMode != 1U) return false;
    if (!st.bootFbPhys || !st.bootFbBytes) return false;
    if (!st.smmuIsoMmio.mapRange(kSmmuIsoBase, kSmmuIsoFullSpan)) {
        IOLog("orin-disp: Stage2 smmu_iso full map (16 MiB) failed\n");
        return false;
    }
    const uint32_t idr0 = mmioRead32(&st.smmuIsoMmio, kSmmuIdr0);
    const uint32_t idr1 = mmioRead32(&st.smmuIsoMmio, kSmmuIdr1);
    const uint32_t idr2 = mmioRead32(&st.smmuIsoMmio, kSmmuIdr2);
    const uint32_t scr0 = mmioRead32(&st.smmuIsoMmio, kSmmuScr0);
    const uint32_t gfsr = mmioRead32(&st.smmuIsoMmio, kSmmuGfsr);
    const bool exids = ((idr0 & kSmmuIdr0Exids) != 0U) && ((scr0 & kSmmuScr0ExidEnable) != 0U);
    const uint32_t numSmrg = idr0 & kSmmuIdr0NumSmrgMask;
    const uint32_t numCb = idr1 & kSmmuIdr1NumCbMask;
    const uint32_t numS2cb = (idr1 >> kSmmuIdr1NumS2cbShift) & kSmmuIdr1NumS2cbMask;
    const uint32_t pageSz = smmuPageSize(idr1);
    if ((idr0 & kSmmuIdr0S1ts) == 0U || (idr2 & kSmmuIdr2Ptfsv8_4k) == 0U ||
        numSmrg == 0U || numCb <= numS2cb || gfsr != 0U) {
        IOLog("orin-disp: Stage2 smmu_iso unsupported/fault idr0=0x%08x idr1=0x%08x idr2=0x%08x gfsr=0x%08x\n",
              idr0, idr1, idr2, gfsr);
        st.smmuIsoMmio.unmap();
        return false;
    }
    const uint32_t smrgCap = (numSmrg > 128U) ? 128U : numSmrg;
    uint32_t freeSlot = 0xFFFFFFFFU;
    uint64_t cbUsedLo = 0ULL;
    uint64_t cbUsedHi = 0ULL;
    for (uint32_t i = 0U; i < smrgCap; ++i) {
        const uint32_t smr = mmioRead32(&st.smmuIsoMmio, kSmmuSmrBase + i * 4U);
        const uint32_t s2cr = mmioRead32(&st.smmuIsoMmio, kSmmuS2crBase + i * 4U);
        const bool used = exids ? ((s2cr & kSmmuS2crExidValid) != 0U) : ((smr & kSmmuSmrValid) != 0U);
        if (!used) {
            if (freeSlot == 0xFFFFFFFFU) freeSlot = i;
            continue;
        }
        const uint32_t s2Type = (s2cr >> kSmmuS2crTypeShift) & 0x3U;
        if (s2Type == kSmmuS2crTypeTrans) {
            const uint32_t refCb = s2cr & kSmmuS2crCbIdxMask;
            if (refCb < 64U) cbUsedLo |= (1ULL << refCb);
            else if (refCb < 128U) cbUsedHi |= (1ULL << (refCb - 64U));
        }
    }
    // Read-only MC_SID diagnostic: verify MB1/MB2 programmed NVDISPLAYR/R1 to SID 0x01.
    MmioRegion mcSidMmio = {};
    if (mcSidMmio.mapRange(kMcSidBase, 0x1000ULL)) {
        const uint32_t r0Ov = mmioRead32(&mcSidMmio, kMcSidNvdisplayrOff);
        const uint32_t r0Sc = mmioRead32(&mcSidMmio, kMcSidNvdisplayrOff + 4U);
        const uint32_t r1Ov = mmioRead32(&mcSidMmio, kMcSidNvdisplayr1Off);
        const uint32_t r1Sc = mmioRead32(&mcSidMmio, kMcSidNvdisplayr1Off + 4U);
        IOLog("orin-disp: Stage2 MC_SID nvdisplayr(0x490)=0x%08x/sec=0x%08x nvdisplayr1(0x508)=0x%08x/sec=0x%08x\n",
              r0Ov, r0Sc, r1Ov, r1Sc);
        mcSidMmio.unmap();
    }

    uint32_t freeCb = 0xFFFFFFFFU;
    uint32_t cbOff = 0U;
    uint32_t diagLastOff = 0U;
    uint32_t diagLastSctlr = 0U;
    uint32_t diagLastCbar = 0U;
    // Prefer low Context Banks (matching L4T CB[0..2]) rather than CB[127].
    for (uint32_t ub = numS2cb; ub < numCb; ++ub) {
        const bool cbInUse = (ub < 64U) ? ((cbUsedLo & (1ULL << ub)) != 0ULL)
                                        : ((ub < 128U) && ((cbUsedHi & (1ULL << (ub - 64U))) != 0ULL));
        if (cbInUse) continue;
        const uint32_t off = smmuCbOffset(idr1, ub);
        diagLastOff = off;
        if (off + 0x7F8U > st.smmuIsoMmio.bytes || pageSz + 0x804U + ub * 4U > st.smmuIsoMmio.bytes) {
            continue;
        }
        const uint32_t sctlr = mmioRead32(&st.smmuIsoMmio, off + kSmmuCbSctlr);
        const uint32_t cbar = mmioRead32(&st.smmuIsoMmio, pageSz + ub * 4U);
        diagLastSctlr = sctlr;
        diagLastCbar = cbar;
        if ((sctlr & 1U) == 0U) {
            freeCb = ub;
            cbOff = off;
            break;
        }
    }
    if (freeSlot == 0xFFFFFFFFU || freeCb == 0xFFFFFFFFU) {
        IOLog("orin-disp: Stage2 smmu_iso no free slot=%u cb=%u idr0=0x%08x idr1=0x%08x pg=0x%x numCb=%u s2=%u lastOff=0x%x sctlr=0x%x cbar=0x%x\n",
              freeSlot, freeCb, idr0, idr1, pageSz, numCb, numS2cb, diagLastOff, diagLastSctlr, diagLastCbar);
        st.smmuIsoMmio.unmap();
        return false;
    }

    const size_t l3Bytes = static_cast<size_t>(kScanoutSlots) * kScanoutSlotMaxPages * sizeof(uint64_t);
    if (!allocSmmuTablePage(&st.smmuL0Desc, &st.smmuL0Virt, &st.smmuL0Phys, 4096U) ||
        !allocSmmuTablePage(&st.smmuL1Desc, &st.smmuL1Virt, &st.smmuL1Phys, 4096U) ||
        !allocSmmuTablePage(&st.smmuL2SlotsDesc, &st.smmuL2SlotsVirt, &st.smmuL2SlotsPhys, 4096U) ||
        !allocSmmuTablePage(&st.smmuL2BootDesc, &st.smmuL2BootVirt, &st.smmuL2BootPhys, 4096U) ||
        !allocSmmuTablePage(&st.smmuL3Desc, &st.smmuL3Virt, &st.smmuL3Phys, l3Bytes)) {
        IOLog("orin-disp: Stage2 smmu_iso page-table alloc failed\n");
        releaseSmmuTables(st);
        st.smmuIsoMmio.unmap();
        return false;
    }
    if (!buildSmmuIsoS1Tables(st.smmuL1Virt,
                              st.smmuL2SlotsVirt, st.smmuL2SlotsPhys,
                              st.smmuL2BootVirt, st.smmuL2BootPhys,
                              st.smmuL3Virt, st.smmuL3Phys,
                              st.bootFbPhys, st.bootFbBytes)) {
        IOLog("orin-disp: Stage2 smmu_iso table build rejected bootFb=0x%llx+%llx\n",
              static_cast<unsigned long long>(st.bootFbPhys),
              static_cast<unsigned long long>(st.bootFbBytes));
        releaseSmmuTables(st);
        st.smmuIsoMmio.unmap();
        return false;
    }
    // 4-level 48-bit VA root (L0[0] -> L1, matching L4T CB[2] TCR=0x00802010).
    for (uint32_t i = 0U; i < 512U; ++i) st.smmuL0Virt[i] = 0ULL;
    st.smmuL0Virt[0] = (st.smmuL1Phys & 0x0000FFFFFFFFF000ULL) | kSmmuIsoPteTable;
    dmaCleanPoC(st.smmuL0Virt, 4096U);
    dmaCleanPoC(st.smmuL1Virt, 4096U);
    dmaCleanPoC(st.smmuL2SlotsVirt, 4096U);
    dmaCleanPoC(st.smmuL2BootVirt, 4096U);
    dmaCleanPoC(st.smmuL3Virt, l3Bytes);

    st.smmuSlot = freeSlot;
    st.smmuCb = freeCb;
    st.smmuCbOff = cbOff;
    st.smmuOrigScr0 = scr0;
    st.smmuOrigSmr = mmioRead32(&st.smmuIsoMmio, kSmmuSmrBase + freeSlot * 4U);
    st.smmuOrigS2cr = mmioRead32(&st.smmuIsoMmio, kSmmuS2crBase + freeSlot * 4U);

    // Program Context Bank while disabled (exact L4T Tegra234 CB register values).
    const uint64_t ttbr0 = (static_cast<uint64_t>(st.smmuAsid) << 48) | st.smmuL0Phys;
    const uint64_t ttbr1 = (static_cast<uint64_t>(st.smmuAsid) << 48);
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbSctlr, 0U);
    mmioBarrier(nullptr);
    mmioWrite32(&st.smmuIsoMmio, pageSz + kSmmuGr1Cba2rOff + freeCb * 4U, kSmmuCba2rVa64);
    mmioWrite32(&st.smmuIsoMmio, pageSz + freeCb * 4U, kSmmuCbarS1S2Bypass);
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbActlr, kSmmuCbActlrL4t);
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbTcr2, kSmmuCbTcr2Oa40);
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbTcr, kSmmuCbTcr48Bit4k);
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbTtbr0, static_cast<uint32_t>(ttbr0));
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbTtbr0 + 4U, static_cast<uint32_t>(ttbr0 >> 32));
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbTtbr1, static_cast<uint32_t>(ttbr1));
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbTtbr1 + 4U, static_cast<uint32_t>(ttbr1 >> 32));
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbMair0, kSmmuCbMair0NcWb);
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbMair1, 0xFFFFFFFFU);
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbFsr, 0xFFFFFFFFU);
    if (!stage2SmmuTlbSync(st)) {
        stage2SmmuRollback(st, "tlb-sync-pre");
        st.smmuIsoMmio.unmap();
        return false;
    }
    mmioWrite32(&st.smmuIsoMmio, cbOff + kSmmuCbSctlr, kSmmuCbSctlrEnable);
    mmioBarrier(nullptr);
    const uint32_t cbSctlr = mmioRead32(&st.smmuIsoMmio, cbOff + kSmmuCbSctlr);
    if ((cbSctlr & 1U) == 0U) {
        stage2SmmuRollback(st, "cb-enable-readback");
        st.smmuIsoMmio.unmap();
        return false;
    }

    // Bind SID 0x01 -> freeCb with Tegra234 SMR.MASK=0x7F80 (matches L4T smr=0xFF800001),
    // clear GFSR, flush global TLBs, and enable SMMU with L4T sCR0 (minus USFCFG).
    const uint32_t s2crVal = (kSmmuS2crTypeTrans << kSmmuS2crTypeShift) |
                             (freeCb & kSmmuS2crCbIdxMask) |
                             (exids ? kSmmuS2crExidValid : 0U);
    const uint32_t smrVal = (exids ? 0U : kSmmuSmrValid) | kSmmuSmrTegra234Mask |
                            static_cast<uint32_t>(kSidIsoNvdisplay);
    mmioWrite32(&st.smmuIsoMmio, kSmmuGfsr, 0xFFFFFFFFU);
    mmioWrite32(&st.smmuIsoMmio, kSmmuS2crBase + freeSlot * 4U, s2crVal);
    mmioWrite32(&st.smmuIsoMmio, kSmmuSmrBase + freeSlot * 4U, smrVal);
    (void)stage2SmmuGlobalTlbSync(st);
    mmioWrite32(&st.smmuIsoMmio, kSmmuScr0, kSmmuScr0L4tNoUsf);
    mmioBarrier(nullptr);
    (void)stage2SmmuGlobalTlbSync(st);

    // Switch MC_SID NVDISPLAYR/NVDISPLAYR1 from UEFI passthrough (0x7f) to SID 0x01
    // AFTER smmu_iso S1 is live with bootFbPhys identity-mapped (seamless transition, 0 glitch).
    {
        MmioRegion mcSidProg = {};
        if (mcSidProg.mapRange(kMcSidBase, 0x1000ULL)) {
            const uint32_t r0Ov = mmioRead32(&mcSidProg, kMcSidNvdisplayrOff);
            const uint32_t r0Sc = mmioRead32(&mcSidProg, kMcSidNvdisplayrOff + 4U);
            const uint32_t r1Ov = mmioRead32(&mcSidProg, kMcSidNvdisplayr1Off);
            const uint32_t r1Sc = mmioRead32(&mcSidProg, kMcSidNvdisplayr1Off + 4U);
            if ((r0Ov != kSidIsoNvdisplay || r1Ov != kSidIsoNvdisplay) &&
                (r0Sc & 0x01000000U) == 0U && (r0Sc & 0x00000101U) == 0x00000101U &&
                (r1Sc & 0x01000000U) == 0U && (r1Sc & 0x00000101U) == 0x00000101U) {
                st.mcSidOrigR0 = r0Ov;
                st.mcSidOrigR1 = r1Ov;
                mmioWrite32(&mcSidProg, kMcSidNvdisplayrOff, kSidIsoNvdisplay);
                mmioWrite32(&mcSidProg, kMcSidNvdisplayr1Off, kSidIsoNvdisplay);
                mmioBarrier(nullptr);
                st.mcSidProgrammed = true;
                const uint32_t r0Rb = mmioRead32(&mcSidProg, kMcSidNvdisplayrOff);
                const uint32_t r1Rb = mmioRead32(&mcSidProg, kMcSidNvdisplayr1Off);
                IOLog("orin-disp: Stage2 MC_SID programmed nvdisplayr=0x%x->0x%x nvdisplayr1=0x%x->0x%x\n",
                      r0Ov, r0Rb, r1Ov, r1Rb);
            }
            mcSidProg.unmap();
        }
    }
    IOSleep(25);

    const uint32_t rbScr0  = mmioRead32(&st.smmuIsoMmio, kSmmuScr0);
    const uint32_t rbSacr  = mmioRead32(&st.smmuIsoMmio, kSmmuSacr);
    const uint32_t rbSmr   = mmioRead32(&st.smmuIsoMmio, kSmmuSmrBase + freeSlot * 4U);
    const uint32_t rbS2cr  = mmioRead32(&st.smmuIsoMmio, kSmmuS2crBase + freeSlot * 4U);
    const uint32_t rbTcr   = mmioRead32(&st.smmuIsoMmio, cbOff + kSmmuCbTcr);
    const uint32_t rbTcr2  = mmioRead32(&st.smmuIsoMmio, cbOff + kSmmuCbTcr2);
    const uint32_t postGfsr = mmioRead32(&st.smmuIsoMmio, kSmmuGfsr);
    const uint32_t postFsr = mmioRead32(&st.smmuIsoMmio, cbOff + kSmmuCbFsr);
    IOLog("orin-disp: Stage2 smmu_iso rb sCR0=0x%08x->0x%08x sACR=0x%08x smr=0x%08x s2cr=0x%08x cbSctlr=0x%08x tcr=0x%08x tcr2=0x%08x gfsr=0x%x fsr=0x%x\n",
          scr0, rbScr0, rbSacr, rbSmr, rbS2cr, cbSctlr, rbTcr, rbTcr2, postGfsr, postFsr);
    if ((rbScr0 & kSmmuScr0ClientPd) != 0U || postGfsr != 0U || (postFsr & kSmmuCbFsrFaultMask) != 0U) {
        IOLog("orin-disp: Stage2 smmu_iso post-enable fault gfsr=0x%08x cbFsr=0x%08x far=0x%08x_%08x\n",
              postGfsr, postFsr,
              mmioRead32(&st.smmuIsoMmio, cbOff + kSmmuCbFar + 4U),
              mmioRead32(&st.smmuIsoMmio, cbOff + kSmmuCbFar));
        stage2SmmuRollback(st, "post-enable-fault");
        st.smmuIsoMmio.unmap();
        return false;
    }

    st.stage2SmmuActive = true;
    __atomic_store_n(&orin_disp_stage2_smmu, 1U, __ATOMIC_RELEASE);
    IOLog("orin-disp: Stage2 smmu_iso S1 ACTIVE slot=%u cb=%u smr=0x%08x cbOff=0x%x l0Pa=0x%llx bootIdMap=0x%llx+%llx\n",
          freeSlot, freeCb, smrVal, cbOff,
          static_cast<unsigned long long>(st.smmuL0Phys),
          static_cast<unsigned long long>(st.bootFbPhys),
          static_cast<unsigned long long>(st.bootFbBytes));
    return true;
}

extern "C" bool orin_display_cursor_move(int16_t x, int16_t y);

static bool stage2MoveCursor(int32_t x, int32_t y, bool visible) {
    if (!visible) {
        return orin_display_cursor_move(-128, -128);
    }
    if (x < -32768) x = -32768;
    if (x > 32767) x = 32767;
    if (y < -32768) y = -32768;
    if (y > 32767) y = 32767;
    return orin_display_cursor_move(static_cast<int16_t>(x), static_cast<int16_t>(y));
}

static bool stage2SubmitWin0Flip(OrinDisplayState &st, uint32_t hCtxDma, uint32_t strideBytes,
                                 bool nonTearing, uint32_t format) {
    if (!st.stage2Win0Ready || !st.dispMmio.base || !st.win0PbVirt) return false;
    const uint32_t prevArmedCtx = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + 0x240U);
    const uint64_t preVb = __atomic_load_n(&orin_disp_vblank_irqs, __ATOMIC_ACQUIRE);

    uint32_t hNotifCtx = 0U;
    uint32_t notifOff16B = 0U;
    if (st.win0NotifReady && st.win0NotifActive && st.win0NotifVirt) {
        // 64 cacheline-isolated notifier slots (64 B stride = 4 * 16B units; max offset 252 fits 8-bit field).
        const uint32_t slot = (++st.win0NotifSeq) & 0x3FU;
        uint8_t *slotPtr = st.win0NotifVirt + slot * 64U;
        auto *n = reinterpret_cast<volatile uint32_t *>(slotPtr);
        n[0] = 0U; // NV_DISP_NOTIFIER__0_STATUS_NOT_BEGUN
        n[1] = 0U;
        n[2] = 1U; // TIMESTAMP_LO_INVALID
        n[3] = 0U; // TIMESTAMP_HI_INVALID
        dmaCleanInvPoC(slotPtr, 64U);
        hNotifCtx = kStage2NotifCtxHandle;
        notifOff16B = slot * 4U;
        __atomic_store_n(&st.lastPresentedNotifSlot, slot, __ATOMIC_RELEASE);
    }

    bool wrapped = false;
    bool ok = false;
    if (!st.win0AssySeeded) {
        orin_dce::Nvc67eWinTemplate tpl = st.win0Tpl;
        tpl.params = format & 0xFFU;
        ok = st.win0Pb.encodeFullFlip(hCtxDma, strideBytes, nonTearing, tpl, true /*releaseElv*/,
                                      &wrapped, hNotifCtx, notifOff16B, st.win0Mpi);
        if (ok) st.win0AssySeeded = true;
    } else {
        ok = st.win0Pb.encodeFlip(hCtxDma, strideBytes, nonTearing, format, true /*releaseElv*/,
                                  &wrapped, hNotifCtx, notifOff16B, st.win0Mpi);
    }
    if (!ok) return false;
    dmaCleanPoC(st.win0PbVirt, st.win0Pb.sizeBytes);
    __asm__ volatile("dsb sy" ::: "memory");
    const uint64_t subNow = nowUs();
    if (st.prevFlipSubmitUs != 0ULL && subNow > st.prevFlipSubmitUs) {
        const uint64_t fdt = subNow - st.prevFlipSubmitUs;
        if (fdt < 50000ULL) {
            st.activeFlipDtSumUs += fdt;
            ++st.activeFlipSamples;
        }
    }
    st.prevFlipSubmitUs = subNow;
    st.lastPresentedPrevCtx = prevArmedCtx;
    st.lastPresentedVblank  = preVb;
    st.lastPresentedCtx = hCtxDma;
    st.lastPresentedPut = st.win0Pb.putBytes;
    st.lastPresentedSubmitLine = mmioRead32(&st.dispMmio, udispWinAssy(0U) + orin_dce::kNvc67eGetLine) & 0xFFFFU;
    __atomic_store_n(&st.lastPresentedAtUs, subNow, __ATOMIC_RELEASE);
    st.lastPresentedArmed = false;
    st.lastPresentedArmedVb = 0ULL;
    __atomic_store_n(&st.lastPresentedLatched, 0U, __ATOMIC_RELEASE);
    mmioWrite32(&st.dispMmio, udispWinAssy(0U) + 0x00U, st.win0Pb.putBytes);
    __asm__ volatile("dsb sy" ::: "memory");
    return true;
}

static bool stage2BackendStart(void *ctx, uint32_t width, uint32_t height, uint32_t hz) {
    auto *st = static_cast<OrinDisplayState *>(ctx);
    if (!st || !st->stage2FlipActive) return false;
    IOLog("orin-disp: Stage2 NativeDpuBackend started (%ux%u@%uHz, zero-copy win0 ready)\n",
          width, height, hz);
    return true;
}

static void stage2BackendStop(void *ctx) {
    auto *st = static_cast<OrinDisplayState *>(ctx);
    if (!st || !st->stage2Win0Ready) return;
    if (st->bootFbStride >= 64U) {
        stage2SubmitWin0Flip(*st, kStage2BootCtxHandle, static_cast<uint32_t>(st->bootFbStride), true);
    }
}

static bool stage2BackendCanScanout(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount) {
    auto *st = static_cast<OrinDisplayState *>(ctx);
    if (!st || !st->stage2FlipActive || !layers || layerCount != 1U) return false;
    const auto &l = layers[0];
    uint32_t slot = 0U;
    const bool fmtOk = (l.active && !l.ubwc.active && l.format == native_dpu::kFmtBgra8);
    const bool strideOk = ((l.stride & 63U) == 0U && l.stride != 0U && (l.stride >> 6) <= 0x1FFFU);
    const bool iovaOk = stage2SlotFromIova(l.iova, &slot);
    const bool validOk = iovaOk && st->scanoutSlots[slot].valid;
    if (!fmtOk || !strideOk || !validOk) {
        static uint32_t rejectLog = 0U;
        if (rejectLog++ < 4U) {
            IOLog("orin-disp: Stage2 canScanout reject #%u act=%u ubwc=%u fmt=0x%08x stride=%u iova=0x%08x slot=%u valid=%u\n",
                  rejectLog, l.active ? 1U : 0U, l.ubwc.active ? 1U : 0U,
                  l.format, l.stride, l.iova, slot, validOk ? 1U : 0U);
        }
        return false;
    }
    return true;
}

static bool stage2BackendQuerySurfaceFences(void *ctx, const native_dpu::SurfaceKey * /*keys*/,
                                            uint32_t /*count*/, uint32_t *issued,
                                            uint32_t *retired, uint32_t *status) {
    auto *st = static_cast<OrinDisplayState *>(ctx);
    if (!st || !st->stage2FlipActive) return false;
    // NativeNvidiaMetal drains WindowServer submits before swap handoff and NVC67E latches
    // on the next hardware VSync; report ready so NativeLegacyDisplay never stalls on the
    // no-op native_adreno_surface_fence stub.
    if (issued) *issued = 1U;
    if (retired) *retired = 1U;
    if (status) *status = native_dpu::kFenceReadyGlobal;
    return true;
}

extern "C" void nvgpu_flush_l2_for_display(void);

static void stage2FlushSlotPagesCpu(OrinDisplayState &st, uint32_t slot) {
    if (st.stage2SmmuActive && st.smmuL3Virt && slot < kScanoutSlots) {
        const uint64_t *slotL3 = st.smmuL3Virt + static_cast<size_t>(slot) * kScanoutSlotMaxPages;
        uint64_t runStart = 0ULL;
        uint64_t runBytes = 0ULL;
        for (uint32_t i = 0U; i < kScanoutSlotMaxPages; ++i) {
            const uint64_t pte = slotL3[i];
            if ((pte & 3ULL) != 3ULL) break;
            const uint64_t pa = pte & 0x0000FFFFFFFFF000ULL;
            if (runBytes == 0ULL) {
                runStart = pa;
                runBytes = 4096ULL;
            } else if (pa == runStart + runBytes && runBytes < (16ULL << 20)) {
                runBytes += 4096ULL;
            } else {
                flush_dcache64(static_cast<addr64_t>(runStart), static_cast<unsigned>(runBytes), 1);
                runStart = pa;
                runBytes = 4096ULL;
            }
        }
        if (runBytes > 0ULL) {
            flush_dcache64(static_cast<addr64_t>(runStart), static_cast<unsigned>(runBytes), 1);
        }
        __asm__ volatile("dsb sy" ::: "memory");
        return;
    }

    const auto &ss = st.scanoutSlots[slot];
    if (ss.physBase && ss.sizeBytes <= (32ULL << 20)) {
        flush_dcache64(static_cast<addr64_t>(ss.physBase), static_cast<unsigned>(ss.sizeBytes), 1);
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

static unsigned stage2FlushMode(void) {
    // orin-disp-flush:
    //   0 = off
    //   1 = GA10B L2 flush + full 8.3 MiB CPU dcache clean every flip
    //   2 = (default) GA10B L2 flush on every flip (~20 us) + one-time CPU dcache clean on slot map
    //       (GA10B is dma-coherent via SCF, so GPU-rendered WindowServer scanouts only dirty GA10B L2).
    static int cached = -1;
    if (cached < 0) {
        unsigned v = 2U;
        PE_parse_boot_argn("orin-disp-flush", &v, sizeof(v));
        cached = (v <= 2U) ? static_cast<int>(v) : 2;
    }
    return static_cast<unsigned>(cached);
}

static void stage2FlushScanoutToDram(OrinDisplayState &st, uint32_t slot) {
    const unsigned mode = stage2FlushMode();
    if (mode == 0U) return;

    nvgpu_flush_l2_for_display();
    if (mode == 1U) {
        stage2FlushSlotPagesCpu(st, slot);
    } else {
        __asm__ volatile("dsb sy" ::: "memory");
    }
}

static bool stage2BackendPresent(void *ctx, const native_dpu::LayerDesc *layers, uint32_t layerCount,
                                 bool /*fastFlip*/, uint64_t *outLatchHint) {
    auto *st = static_cast<OrinDisplayState *>(ctx);
    if (!st || !st->stage2FlipActive) return false;
    if (!layers || layerCount == 0U) {
        return st->bootFbStride >= 64U &&
               stage2SubmitWin0Flip(*st, kStage2BootCtxHandle, static_cast<uint32_t>(st->bootFbStride), true);
    }
    if (!stage2BackendCanScanout(ctx, layers, layerCount)) return false;
    uint32_t slot = 0U;
    if (!stage2SlotFromIova(layers[0].iova, &slot)) return false;
    const auto &ss = st->scanoutSlots[slot];
    const uint64_t ft0 = nowUs();
    stage2FlushScanoutToDram(*st, slot);
    const uint64_t ft1 = nowUs();
    if (ft1 >= ft0) {
        st->flushTotalUs += (ft1 - ft0);
        ++st->flushSamples;
    }
    const uint32_t curLine = mmioRead32(&st->dispMmio, udispWinAssy(0U) + orin_dce::kNvc67eGetLine) & 0xFFFFU;
    bool subOk = false;
    if (st->stage2VblankImmReady && curLine > st->stage2ElvSafeLine && curLine < st->stage2VfpStartLine) {
        // Post-ELV active scanout: defer until dark VFP/VSync and flip tear-free via
        // VBlank-gated IMMEDIATE. (stage2SubmitWin0Flip records activeFlipDtSumUs once.)
        const uint64_t subNow = nowUs();
        st->pendingImmCtx = ss.ctxHandle;
        st->pendingImmStride = layers[0].stride;
        st->pendingImmFormat = orin_dce::kNvc67eFmtA8R8G8B8;
        st->pendingImmSubmitUs = subNow;
        st->pendingImmSubmitLine = curLine;
        __atomic_store_n(&st->lastPresentedLatched, 0U, __ATOMIC_RELEASE);
        __atomic_store_n(&st->pendingImmFlip, 1U, __ATOMIC_RELEASE);
        subOk = true;
    } else if (st->stage2VblankImmReady && (curLine >= st->stage2VfpStartLine || curLine < st->stage2LoadvLine)) {
        // Already inside dark Vertical Blanking before LOADV: flip IMMEDIATE tear-free right now.
        subOk = stage2SubmitWin0Flip(*st, ss.ctxHandle, layers[0].stride, false /*IMMEDIATE in VBlank*/);
        if (subOk) __atomic_fetch_add(&st->stage2ImmFlips, 1ULL, __ATOMIC_RELAXED);
    } else {
        // Normal hardware NON_TEARING flip (enters ARMED in ~36 us, latches atomically at LOADV).
        subOk = stage2SubmitWin0Flip(*st, ss.ctxHandle, layers[0].stride, true /*NON_TEARING*/);
    }
    if (!subOk) return false;
    const uint64_t f = __atomic_fetch_add(&orin_disp_stage2_flips, 1ULL, __ATOMIC_RELAXED) + 1ULL;
    if (f == 1ULL || f == 60ULL || (f % 600ULL) == 0ULL) {
        const uint32_t curGfsr = st->stage2SmmuActive ? mmioRead32(&st->smmuIsoMmio, kSmmuGfsr) : 0U;
        const uint32_t curFsr  = st->stage2SmmuActive ? mmioRead32(&st->smmuIsoMmio, st->smmuCbOff + kSmmuCbFsr) : 0U;
        const uint64_t avgFlush = st->flushSamples ? (st->flushTotalUs / st->flushSamples) : 0ULL;
        const uint64_t avgLatch = st->latchSamples ? (st->latchTotalUs / st->latchSamples) : 0ULL;
        const uint64_t minLatch = st->latchSamples ? st->latchMinUs : 0ULL;
        const uint64_t avgFlipDt = st->activeFlipSamples ? (st->activeFlipDtSumUs / st->activeFlipSamples) : 0ULL;
        const uint64_t activeFps = avgFlipDt ? (1000000ULL / avgFlipDt) : 0ULL;
        IOLog("orin-disp: Stage2 ZERO-COPY FLIP #%llu slot=%u pa=0x%llx stride=%u put=0x%x gfsr=0x%x fsr=0x%x flush=%lluus notif=%u imm=%llu latch=%llu/%llu/%lluus late=%llu line=%u->%u actDt=%lluus(%llufps)\n",
              static_cast<unsigned long long>(f), slot,
              static_cast<unsigned long long>(ss.physBase), layers[0].stride, st->lastPresentedPut,
              curGfsr, curFsr, static_cast<unsigned long long>(avgFlush),
              st->win0NotifActive ? 1U : 0U,
              static_cast<unsigned long long>(__atomic_load_n(&st->stage2ImmFlips, __ATOMIC_RELAXED)),
              static_cast<unsigned long long>(minLatch),
              static_cast<unsigned long long>(avgLatch),
              static_cast<unsigned long long>(st->latchMaxUs),
              static_cast<unsigned long long>(st->latchLateCount),
              st->lastPresentedSubmitLine, st->lastPresentedLatchLine,
              static_cast<unsigned long long>(avgFlipDt),
              static_cast<unsigned long long>(activeFps));
        // Reset per-window stats every 600 flips so steady-state drag numbers aren't masked by boot.
        if (f >= 600ULL) {
            st->latchTotalUs = 0ULL;
            st->latchSamples = 0ULL;
            st->latchMinUs = UINT64_MAX;
            st->latchMaxUs = 0ULL;
            st->latchLateCount = 0ULL;
            st->activeFlipDtSumUs = 0ULL;
            st->activeFlipSamples = 0ULL;
        }
    }
    if (outLatchHint) *outLatchHint = mach_absolute_time();
    return true;
}

static bool stage2BackendPollLatched(void *ctx, uint64_t *outConfirmAbs) {
    auto *st = static_cast<OrinDisplayState *>(ctx);
    if (!st || !st->stage2Win0Ready || !st->dispMmio.base) return true;
    if (__atomic_load_n(&st->pendingImmFlip, __ATOMIC_ACQUIRE) != 0U) {
        return false;
    }
    const uint32_t getOff = mmioRead32(&st->dispMmio, udispWinAssy(0U) + 0x04U);
    if (getOff != st->lastPresentedPut) {
        return false;
    }

    bool latched = false;
    if (st->win0NotifActive && st->win0NotifVirt) {
        // Hardware-exact NVC67E LOADV completion notifier: NVDisplay writes STATUS=BEGUN(1)
        // or FINISHED(2) to this 64B-isolated DRAM slot at the exact LOADV edge when
        // ARMED -> ACTIVE promotes the new surface onto HDMI (and the previous surface
        // is 100% off-screen).
        const uint32_t slot = __atomic_load_n(&st->lastPresentedNotifSlot, __ATOMIC_ACQUIRE) & 0x3FU;
        uint8_t *slotPtr = st->win0NotifVirt + slot * 64U;
        dmaCleanInvPoC(slotPtr, 64U);
        const uint32_t w0 = *reinterpret_cast<const volatile uint32_t *>(slotPtr);
        const uint32_t status = (w0 >> orin_dce::kNvDispNotifStatusShift) &
                                orin_dce::kNvDispNotifStatusMask;
        latched = (status != orin_dce::kNvDispNotifStatusNotBegun);
    } else {
        // VBlank-gated fallback: NVC67E promotes ASSY -> ARMED within ~50 us (BEFORE LOADV),
        // so ARMED matching lastPresentedCtx is NOT yet on-screen. Wait until at least one
        // hardware VBlank has elapsed AFTER the flip entered ARMED so the previous scanout
        // surface is never retired back to WindowServer mid-frame.
        const uint32_t armedCtx = mmioRead32(&st->dispMmio, udispWinAssy(0U) + 0x800U + 0x240U);
        if (armedCtx == st->lastPresentedCtx) {
            const uint64_t curVb = __atomic_load_n(&orin_disp_vblank_irqs, __ATOMIC_ACQUIRE);
            if (!st->lastPresentedArmed) {
                st->lastPresentedArmed = true;
                st->lastPresentedArmedVb = curVb;
            }
            latched = (curVb > st->lastPresentedArmedVb);
        }
    }

    if (latched) {
        if (__atomic_exchange_n(&st->lastPresentedLatched, 1U, __ATOMIC_ACQ_REL) == 0U) {
            const uint64_t now = nowUs();
            st->lastPresentedLatchLine = mmioRead32(&st->dispMmio, udispWinAssy(0U) + orin_dce::kNvc67eGetLine) & 0xFFFFU;
            const uint64_t subAt = __atomic_load_n(&st->lastPresentedAtUs, __ATOMIC_ACQUIRE);
            if (now >= subAt) {
                const uint64_t dt = now - subAt;
                st->latchTotalUs += dt;
                ++st->latchSamples;
                if (dt < st->latchMinUs) st->latchMinUs = dt;
                if (dt > st->latchMaxUs) st->latchMaxUs = dt;
                if (dt > 17500ULL) {
                    ++st->latchLateCount;
                    static uint32_t lateLog = 0U;
                    if (lateLog++ < 8U) {
                        IOLog("orin-disp: Stage2 LATE FLIP #%u dt=%lluus line=%u->%u mpi=%u\n",
                              lateLog, static_cast<unsigned long long>(dt),
                              st->lastPresentedSubmitLine, st->lastPresentedLatchLine, st->win0Mpi);
                    }
                }
            }
        }
        if (outConfirmAbs) {
            if (st->win0NotifActive) {
                *outConfirmAbs = mach_absolute_time();
            } else {
                const uint64_t vb = __atomic_load_n(&orin_disp_vblank_last_abs, __ATOMIC_ACQUIRE);
                *outConfirmAbs = vb ? vb : mach_absolute_time();
            }
        }
    }
    return latched;
}

static bool startDceStage2Scanout(OrinDisplayState &st, uint32_t activeHead) {
    using namespace orin_dce;
    if (st.flipMode == 0U && st.cursorMode == 0U) return false;
    if (!st.bootFbPhys || !st.bootFbBytes || !st.bootFbStride) {
        IOLog("orin-disp: Stage2 skipped (missing boot GOP geometry)\n");
        return false;
    }
    if (!st.dispMmio.mapRange(kNvdisplayMmioBase, kNvdisplayMmioSize)) {
        IOLog("orin-disp: Stage2 failed to map display@0x%llx\n",
              static_cast<unsigned long long>(kNvdisplayMmioBase));
        return false;
    }

    uint8_t *rpcBuf = st.dceRpcBuf;
    const uint32_t rpcCap = static_cast<uint32_t>(sizeof(st.dceRpcBuf));
    uint32_t rxLen = 0U;
    const IOOptionBits dmaOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                 static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                                 static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);

    // 1. Allocate 64 KiB DISP_INST_MEM (64K-aligned, <40-bit) and register via WRITE_INST_MEM.
    st.dispInstDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, dmaOpts, kDispInstMemBytes, 0x000000FFFFFF0000ULL);
    if (!st.dispInstDesc || st.dispInstDesc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        IOLog("orin-disp: Stage2 DISP_INST_MEM alloc/prepare failed\n");
        OSSafeReleaseNULL(st.dispInstDesc);
        return false;
    }
    IOByteCount segLen = 0U;
    st.dispInstPhys = static_cast<uint64_t>(st.dispInstDesc->getPhysicalSegment(0U, &segLen, kIOMemoryMapperNone));
    st.dispInstVirt = static_cast<uint8_t *>(st.dispInstDesc->getBytesNoCopy());
    if (!st.dispInstVirt || segLen < kDispInstMemBytes || (st.dispInstPhys & 0xFFFFULL) != 0ULL || (st.dispInstPhys >> 40) != 0ULL) {
        IOLog("orin-disp: Stage2 DISP_INST_MEM bad phys=0x%llx len=%llu\n",
              static_cast<unsigned long long>(st.dispInstPhys), static_cast<unsigned long long>(segLen));
        return false;
    }
    __builtin_memset(st.dispInstVirt, 0, kDispInstMemBytes);
    dispInstMemWriteCtxDma(st.dispInstVirt, kStage2BootInstOff, st.bootFbPhys, st.bootFbBytes, false, false);
    uint32_t bootHashSlot = 0U, bootHashSlot0 = 0U;
    // Bind both our handle (0xD000B000) and UEFI's 'DAVE' (0x45564144) to boot GOP PA
    // for both dceRmClient (clientId=1) and clientId=0 (distinct hash slots, zero collision).
    dispInstMemBindHash(st.dispInstVirt, st.dceRmClient, kStage2BootCtxHandle, kStage2BootInstOff, kDispChnNumWin0, &bootHashSlot);
    dispInstMemBindHash(st.dispInstVirt, 0U, kStage2BootCtxHandle, kStage2BootInstOff, kDispChnNumWin0, &bootHashSlot0);
    dispInstMemBindHash(st.dispInstVirt, st.dceRmClient, 0x45564144U, kStage2BootInstOff, kDispChnNumWin0);
    dispInstMemBindHash(st.dispInstVirt, 0U, 0x45564144U, kStage2BootInstOff, kDispChnNumWin0);
    dmaCleanPoC(st.dispInstVirt, kDispInstMemBytes);

    Nv2080DispWriteInstMemParams imParams = {};
    imParams.instMemPhysAddr     = st.dispInstPhys;
    imParams.instMemSize         = kDispInstMemBytes;
    imParams.instMemAddrSpace    = kAddrSpaceSysmem;
    imParams.instMemCpuCacheAttr = kMemAttrCached;
    uint32_t txLen = buildGspRmControlRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmSubdevice,
                                          kCtrlDispWriteInstMem, &imParams, sizeof(imParams));
    const bool imOk = dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen);
    const auto *imHdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
    IOLog("orin-disp: Stage2 WRITE_INST_MEM ok=%u res=0x%x pa=0x%llx hashSlot=%u/%u\n",
          imOk ? 1U : 0U, imHdr->rpcResult,
          static_cast<unsigned long long>(st.dispInstPhys), bootHashSlot, bootHashSlot0);
    if (!imOk) return false;

    // 2. Allocate NVC670_DISPLAY parent object under Device (does NOT touch SOR/link training).
    txLen = buildGspRmAllocRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmDevice,
                               st.dceRmDisplay, kNvClassDispC670, nullptr, 0U);
    const bool dispOk = dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen);
    const auto *dispHdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
    IOLog("orin-disp: Stage2 RM_ALLOC NVC670_DISPLAY ok=%u res=0x%x hDisp=0x%08x\n",
          dispOk ? 1U : 0U, dispHdr->rpcResult, st.dceRmDisplay);
    if (!dispOk) return false;

    // 2b. Allocate NVC67D_CORE_CHANNEL_DMA before satellite channels (NVC67E/NVC67A require Core
    // per disp_channel.c:506 / nvkms-evo.c:5300). No Core UPDATE is pushed, preserving UEFI modeset.
    bool coreReady = false;
    if (st.flipMode == 1U || st.flipMode >= 3U || st.cursorMode != 0U) {
        st.corePbDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, dmaOpts, 4096U, 0x000000FFFFFFF000ULL);
        if (st.corePbDesc && st.corePbDesc->prepare(kIODirectionInOut) == kIOReturnSuccess) {
            IOByteCount cSeg = 0U;
            st.corePbPhys = static_cast<uint64_t>(st.corePbDesc->getPhysicalSegment(0U, &cSeg, kIOMemoryMapperNone));
            st.corePbVirt = static_cast<uint8_t *>(st.corePbDesc->getBytesNoCopy());
            if (st.corePbVirt && cSeg >= 4096U && (st.corePbPhys & 0xFFFULL) == 0ULL && (st.corePbPhys >> 40) == 0ULL) {
                __builtin_memset(st.corePbVirt, 0, 4096U);
                dmaCleanPoC(st.corePbVirt, 4096U);
                Nv2080DispChannelPushbufferParams corePb = {};
                corePb.addressSpace     = kAddrSpaceSysmem;
                corePb.physicalAddr     = st.corePbPhys;
                corePb.limit            = 4095ULL;
                corePb.cacheSnoop       = 0U;
                corePb.hclass           = kNvClassCoreC67D;
                corePb.channelInstance  = 0U;
                corePb.valid            = 1U;
                corePb.pbTargetAperture = kPbTargetPhysNvm;
                corePb.channelPBSize    = kPbSize4Kb;
                corePb.subDeviceId      = 0U;
                txLen = buildGspRmControlRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmSubdevice,
                                             kCtrlDispChannelPushbuf, &corePb, sizeof(corePb));
                const bool corePbOk = dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen);
                const uint32_t corePbRes = reinterpret_cast<const RpcMessageHeader *>(rpcBuf)->rpcResult;

                Nv50VaioChannelDmaAllocParams coreParams = {};
                coreParams.channelInstance = 0U;
                coreParams.channelPBSize   = kPbSize4Kb;
                txLen = buildGspRmAllocRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmDisplay,
                                           st.dceRmCore, kNvClassCoreC67D, &coreParams, sizeof(coreParams));
                const bool coreOk = dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen);
                const uint32_t coreRes = reinterpret_cast<const RpcMessageHeader *>(rpcBuf)->rpcResult;
                coreReady = corePbOk && coreOk;
                IOLog("orin-disp: Stage2 NVC67D_CORE pbOk=%u(0x%x) allocOk=%u(0x%x) pbPa=0x%llx\n",
                      corePbOk ? 1U : 0U, corePbRes, coreOk ? 1U : 0U, coreRes,
                      static_cast<unsigned long long>(st.corePbPhys));
            }
        }
    }

    // 3. Optional Hardware Cursor PIO Channel (NVC67A) on activeHead.
    // Mirror disp_channel.c:867: send CHANNEL_PUSHBUFFER(valid=0) before PIO RM_ALLOC.
    if (st.cursorMode != 0U && !coreReady) {
        IOLog("orin-disp: Stage2 skipping NVC67A_CURSOR (NVC67D_CORE not ready)\n");
    } else if (st.cursorMode != 0U) {
        Nv2080DispChannelPushbufferParams cursPb = {};
        cursPb.hclass          = kNvClassCursC67A;
        cursPb.channelInstance = activeHead;
        cursPb.valid           = 0U;
        txLen = buildGspRmControlRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmSubdevice,
                                     kCtrlDispChannelPushbuf, &cursPb, sizeof(cursPb));
        const bool cpbOk = dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen);
        const uint32_t cpbRes = reinterpret_cast<const RpcMessageHeader *>(rpcBuf)->rpcResult;

        Nv50VaioChannelPioAllocParams cp = {};
        cp.channelInstance = activeHead;
        txLen = buildGspRmAllocRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmDisplay,
                                   st.dceRmCurs0, kNvClassCursC67A, &cp, sizeof(cp));
        const bool cursOk = dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen);
        const auto *cursHdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
        const auto *cursAlloc = reinterpret_cast<const RpcGspRmAllocHeader *>(rpcBuf + sizeof(RpcMessageHeader));
        const uint32_t cursFree = mmioRead32(&st.dispMmio, udispCursAssy(activeHead) + 0x08U);
        st.stage2CursorReady = cursOk && (cursFree > 0U && cursFree != 0xFFFFFFFFU);
        IOLog("orin-disp: Stage2 RM_ALLOC NVC67A_CURSOR(head=%u) pbOk=%u(0x%x) ok=%u res=0x%x st=0x%x cursFree=%u ready=%u\n",
              activeHead, cpbOk ? 1U : 0U, cpbRes,
              cursOk ? 1U : 0U, cursHdr->rpcResult, cursAlloc->status, cursFree,
              st.stage2CursorReady ? 1U : 0U);
        if (!cursOk) {
            dceDumpTraceLog(st, "c67a_fail");
        } else if (st.stage2CursorReady) {
            // Live hardware cursor PIO self-test: write (120, 80) -> UPDATE -> read back ASSY/ARMED + FREE.
            const uint32_t cBase = udispCursAssy(activeHead);
            const uint32_t xyTest = (120U & 0xFFFFU) | ((80U & 0xFFFFU) << 16);
            mmioWrite32(&st.dispMmio, cBase + 0x208U, xyTest);
            mmioWrite32(&st.dispMmio, cBase + 0x200U, 1U); // NVC67A_UPDATE_RELEASE_ELV_TRUE
            __asm__ volatile("dsb sy" ::: "memory");
            IOSleep(20);
            const uint32_t cAssy  = mmioRead32(&st.dispMmio, cBase + 0x208U);
            const uint32_t cArmed = mmioRead32(&st.dispMmio, cBase + 0x800U + 0x208U);
            const uint32_t cFree2 = mmioRead32(&st.dispMmio, cBase + 0x08U);
            // Reset hotspot back to (0, 0) cleanly.
            mmioWrite32(&st.dispMmio, cBase + 0x208U, 0U);
            mmioWrite32(&st.dispMmio, cBase + 0x200U, 1U);
            __asm__ volatile("dsb sy" ::: "memory");
            IOLog("orin-disp: Stage2 NVC67A_CURSOR PIO-TEST want=0x%08x assy=0x%08x armed=0x%08x free=%u->%u\n",
                  xyTest, cAssy, cArmed, cursFree, cFree2);
        }
    }

    if (st.flipMode == 0U) return st.stage2CursorReady;

    // 4. Allocate 4 KiB pushbuffer for win0 and register via INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER.
    st.win0PbDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, dmaOpts, 4096U, 0x000000FFFFFFF000ULL);
    if (!st.win0PbDesc || st.win0PbDesc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        IOLog("orin-disp: Stage2 win0 PB alloc/prepare failed\n");
        OSSafeReleaseNULL(st.win0PbDesc);
        return false;
    }
    segLen = 0U;
    st.win0PbPhys = static_cast<uint64_t>(st.win0PbDesc->getPhysicalSegment(0U, &segLen, kIOMemoryMapperNone));
    st.win0PbVirt = static_cast<uint8_t *>(st.win0PbDesc->getBytesNoCopy());
    if (!st.win0PbVirt || segLen < 4096U || (st.win0PbPhys & 0xFFFULL) != 0ULL || (st.win0PbPhys >> 40) != 0ULL) {
        IOLog("orin-disp: Stage2 win0 PB bad phys=0x%llx len=%llu\n",
              static_cast<unsigned long long>(st.win0PbPhys), static_cast<unsigned long long>(segLen));
        return false;
    }
    st.win0Pb.init(st.win0PbVirt, 4096U);
    dmaCleanPoC(st.win0PbVirt, 4096U);

    Nv2080DispChannelPushbufferParams pbParams = {};
    pbParams.addressSpace     = kAddrSpaceSysmem;
    pbParams.physicalAddr     = st.win0PbPhys;
    pbParams.limit            = 4095ULL;
    pbParams.cacheSnoop       = 0U;
    pbParams.hclass           = kNvClassWinC67E;
    pbParams.channelInstance  = 0U;
    pbParams.valid            = 1U;
    pbParams.pbTargetAperture = kPbTargetPhysNvm;
    pbParams.channelPBSize    = kPbSize4Kb;
    pbParams.subDeviceId      = 0U;
    txLen = buildGspRmControlRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmSubdevice,
                                 kCtrlDispChannelPushbuf, &pbParams, sizeof(pbParams));
    const bool pbOk = dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen);
    const auto *pbHdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
    IOLog("orin-disp: Stage2 CHANNEL_PUSHBUFFER(win0) ok=%u res=0x%x pbPa=0x%llx\n",
          pbOk ? 1U : 0U, pbHdr->rpcResult, static_cast<unsigned long long>(st.win0PbPhys));
    if (!pbOk) return false;

    // 5. Allocate NVC67E_WINDOW_CHANNEL_DMA (instance 0 = UEFI live win0).
    Nv50VaioChannelDmaAllocParams winParams = {};
    winParams.channelInstance = 0U;
    winParams.hObjectBuffer   = 0U;
    winParams.offset          = 0U;
    winParams.channelPBSize   = kPbSize4Kb;
    txLen = buildGspRmAllocRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmDisplay,
                               st.dceRmWin0, kNvClassWinC67E, &winParams, sizeof(winParams));
    const bool winOk = dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen);
    const auto *winHdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
    const auto *winAlloc = reinterpret_cast<const RpcGspRmAllocHeader *>(rpcBuf + sizeof(RpcMessageHeader));
    const uint32_t prePut = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x00U);
    const uint32_t preGet = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x04U);
    const uint32_t preCtx = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + 0x240U);
    const uint32_t preNotif = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + kNvc67eSetCtxDmaNotif);
    const uint32_t preSem   = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + kNvc67eSetCtxDmaSem);
    const uint32_t preAcq   = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + kNvc67eSetCtxDmaAcqSem);
    const uint32_t prePres  = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + kNvc67eSetPresentControl);
    const uint32_t preIlock = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + kNvc67eSetInterlockFlags);
    const uint32_t coreW0   = mmioRead32(&st.dispMmio, kUdispCoreArmed + 0x1000U);
    const uint32_t coreAssyW0 = mmioRead32(&st.dispMmio, kUdispCoreAssy + 0x1000U);
    const uint32_t coreHeadArm = mmioRead32(&st.dispMmio, kUdispCoreArmed + 0x2008U);
    const uint32_t coreHeadAsy = mmioRead32(&st.dispMmio, kUdispCoreAssy + 0x2008U);
    const uint32_t coreIlock   = mmioRead32(&st.dispMmio, kUdispCoreArmed + 0x0218U);
    const uint32_t coreWIlock  = mmioRead32(&st.dispMmio, kUdispCoreArmed + 0x021CU);
    IOLog("orin-disp: Stage2 RM_ALLOC NVC67E_WIN0 ok=%u res=0x%x st=0x%x pre(put=0x%x get=0x%x ctx=0x%08x notif=0x%x sem=0x%x acq=0x%x pres=0x%x ilock=0x%x)\n",
          winOk ? 1U : 0U, winHdr->rpcResult, winAlloc->status, prePut, preGet, preCtx,
          preNotif, preSem, preAcq, prePres, preIlock);
    IOLog("orin-disp: Stage2 CORE state w0(asy=0x%x arm=0x%x) head0(asy=0x%x arm=0x%x) ilock=0x%x wIlock=0x%x\n",
          coreAssyW0, coreW0, coreHeadAsy, coreHeadArm, coreIlock, coreWIlock);
    if (!winOk) {
        dceDumpTraceLog(st, "c67e_w0_fail");
        // Diagnostic probe: test unused win1 (non-UEFI) to distinguish win0-busy vs core-channel-required.
        pbParams.channelInstance = 1U;
        txLen = buildGspRmControlRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmSubdevice,
                                     kCtrlDispChannelPushbuf, &pbParams, sizeof(pbParams));
        const bool pb1Ok = dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen);
        winParams.channelInstance = 1U;
        txLen = buildGspRmAllocRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmDisplay,
                                   st.dceRmWin0 + 1U, kNvClassWinC67E, &winParams, sizeof(winParams));
        const bool win1Ok = dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen);
        const auto *w1Hdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
        IOLog("orin-disp: Stage2 probe NVC67E_WIN1 pbOk=%u ok=%u res=0x%x\n",
              pb1Ok ? 1U : 0U, win1Ok ? 1U : 0U, w1Hdr->rpcResult);
        if (!win1Ok) dceDumpTraceLog(st, "c67e_w1_fail");
        return false;
    }

    st.stage2Win0Ready = true;

    // Snapshot UEFI's live ARMED win0 geometry/composition registers BEFORE first UPDATE
    // (RM_ALLOC zeroes ASSY; seeding ASSY from ARMED preserves exact 1920x1080 scanout & passes FE mcheck!).
    const uint32_t wArm = udispWinAssy(0U) + 0x800U;
    st.win0Tpl.size       = mmioRead32(&st.dispMmio, wArm + kNvc67eSetSize);
    st.win0Tpl.storage    = mmioRead32(&st.dispMmio, wArm + kNvc67eSetStorage);
    st.win0Tpl.params     = mmioRead32(&st.dispMmio, wArm + kNvc67eSetParams);
    st.win0Tpl.pointIn    = mmioRead32(&st.dispMmio, wArm + kNvc67eSetPointIn0);
    st.win0Tpl.sizeIn     = mmioRead32(&st.dispMmio, wArm + kNvc67eSetSizeIn);
    st.win0Tpl.sizeOut    = mmioRead32(&st.dispMmio, wArm + kNvc67eSetSizeOut);
    st.win0Tpl.scaler     = mmioRead32(&st.dispMmio, wArm + kNvc67eSetInputScaler);
    st.win0Tpl.compCtl    = mmioRead32(&st.dispMmio, wArm + kNvc67eSetCompControl);
    st.win0Tpl.compAlpha  = mmioRead32(&st.dispMmio, wArm + kNvc67eSetCompAlpha);
    st.win0Tpl.compFactor = mmioRead32(&st.dispMmio, wArm + kNvc67eSetCompFactor);
    if (st.win0Tpl.size == 0U)    st.win0Tpl.size    = (st.height << 16) | st.width;
    if (st.win0Tpl.sizeIn == 0U)  st.win0Tpl.sizeIn  = st.win0Tpl.size;
    if (st.win0Tpl.sizeOut == 0U) st.win0Tpl.sizeOut = st.win0Tpl.size;
    if (st.win0Tpl.params == 0U)  st.win0Tpl.params  = kNvc67eFmtA8R8G8B8;
    st.win0AssySeeded = false;
    IOLog("orin-disp: Stage2 WIN0 ARMED tpl sz=0x%08x stg=0x%x par=0x%x pt=0x%x in=0x%08x out=0x%08x scl=0x%x cmp=0x%x/0x%x/0x%x\n",
          st.win0Tpl.size, st.win0Tpl.storage, st.win0Tpl.params, st.win0Tpl.pointIn,
          st.win0Tpl.sizeIn, st.win0Tpl.sizeOut, st.win0Tpl.scaler,
          st.win0Tpl.compCtl, st.win0Tpl.compAlpha, st.win0Tpl.compFactor);

    // 6. Allocate 4 KiB NISO completion notifier page (64 cacheline-isolated slots) and bind
    //    kStage2NotifCtxHandle in DISP_INST_MEM (read/write, sysmem via smmu_niso0 bypass).
    st.win0NotifReady = false;
    st.win0NotifActive = false;
    st.win0NotifDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, dmaOpts, 4096U, 0x000000FFFFFFF000ULL);
    if (st.win0NotifDesc && st.win0NotifDesc->prepare(kIODirectionInOut) == kIOReturnSuccess) {
        IOByteCount nSeg = 0U;
        st.win0NotifPhys = static_cast<uint64_t>(st.win0NotifDesc->getPhysicalSegment(0U, &nSeg, kIOMemoryMapperNone));
        st.win0NotifVirt = static_cast<uint8_t *>(st.win0NotifDesc->getBytesNoCopy());
        if (st.win0NotifVirt && nSeg >= 4096U && (st.win0NotifPhys & 0xFFFULL) == 0ULL &&
            (st.win0NotifPhys >> 40) == 0ULL) {
            __builtin_memset(st.win0NotifVirt, 0, 4096U);
            dmaCleanInvPoC(st.win0NotifVirt, 4096U);
            if (dispInstMemWriteCtxDma(st.dispInstVirt, kStage2NotifInstOff,
                                       st.win0NotifPhys, 4096U, false /*blockLinear*/, true /*readWrite*/) &&
                stage2BindCtxDmaBothClients(st.dispInstVirt, st.dceRmClient, kStage2NotifCtxHandle,
                                            kStage2NotifInstOff, kDispChnNumWin0)) {
                dmaCleanPoC(st.dispInstVirt, kDispInstMemBytes);
                st.win0NotifReady = true;
                st.win0NotifActive = true; // Tentatively enable for SELF-FLIP hardware proof
            }
        }
    }

    // 6b. Non-destructive hardware self-flip proof onto UEFI's own GOP framebuffer PA
    //     (with RELEASE_ELV=1 & INTERLOCK=0 so FE promotes ASSY -> ARMED -> ACTIVE at LOADV).
    const uint64_t flipT0 = nowUs();
    if (!stage2SubmitWin0Flip(st, kStage2BootCtxHandle, static_cast<uint32_t>(st.bootFbStride), true)) {
        IOLog("orin-disp: Stage2 self-flip encode failed (stride=%llu)\n",
              static_cast<unsigned long long>(st.bootFbStride));
        st.stage2Win0Ready = false;
        return false;
    }
    bool selfLatched = false;
    const uint64_t flipDeadline = nowUs() + 50000ULL;
    while (nowUs() < flipDeadline) {
        if (st.win0NotifActive) {
            if (stage2BackendPollLatched(&st, nullptr)) {
                selfLatched = true;
                break;
            }
        } else {
            const uint32_t g = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x04U);
            const uint32_t a = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + 0x240U);
            if (g == st.lastPresentedPut && a == kStage2BootCtxHandle) {
                selfLatched = true;
                break;
            }
        }
        IOSleep(1);
    }
    const uint64_t flipLatUs = nowUs() - flipT0;
    const uint32_t postPut  = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x00U);
    const uint32_t postGet  = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x04U);
    const uint32_t postAssy = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x240U);
    const uint32_t postCtx  = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + 0x240U);
    const uint32_t postPres = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + kNvc67eSetPresentControl);
    const uint32_t winLine  = mmioRead32(&st.dispMmio, udispWinAssy(0U) + kNvc67eGetLine);
    uint32_t notifW0 = 0U, notifW2 = 0U, notifW3 = 0U;
    if (st.win0NotifReady && st.win0NotifVirt) {
        uint8_t *slotPtr = st.win0NotifVirt + st.lastPresentedNotifSlot * 64U;
        dmaCleanInvPoC(slotPtr, 64U);
        const auto *n = reinterpret_cast<const volatile uint32_t *>(slotPtr);
        notifW0 = n[0];
        notifW2 = n[2];
        notifW3 = n[3];
    }
    if (st.win0NotifActive && !selfLatched) {
        // Hardware notifier did not write within 50 ms; fall back to VBlank-gated latch
        // if FE still promoted ASSY -> ARMED cleanly.
        IOLog("orin-disp: Stage2 NOTIFIER silent pa=0x%llx w0=0x%08x w2=0x%08x w3=0x%08x -> VBlank-gated fallback\n",
              static_cast<unsigned long long>(st.win0NotifPhys), notifW0, notifW2, notifW3);
        st.win0NotifActive = false;
        st.win0AssySeeded = false; // Re-seed ASSY with hNotifCtx=0 on next flip
        selfLatched = (postGet == st.lastPresentedPut && postCtx == kStage2BootCtxHandle);
    }
    IOLog("orin-disp: Stage2 SELF-FLIP %s lat=%lluus notif=%u(w0=0x%08x ts=0x%08x_%08x) post(put=0x%x get=0x%x assyCtx=0x%08x armedCtx=0x%08x armedPres=0x%x want=0x%08x winLine=0x%08x)\n",
          selfLatched ? "PASS" : "TIMEOUT", static_cast<unsigned long long>(flipLatUs),
          st.win0NotifActive ? 1U : 0U, notifW0, notifW3, notifW2,
          postPut, postGet, postAssy, postCtx, postPres, kStage2BootCtxHandle, winLine);

    // 7. If Step 6 latched cleanly, prove a REAL 2-handle A->B->A dynamic DISP_INST_MEM +
    //    fast-path encodeFlip() roundtrip (0xD000B000 -> 0xD000B001 -> 0xD000B000)
    //    using full bootFbBytes (NVDisplay FE mcheck requires limit-base+1 >= height*stride!).
    if (selfLatched && st.bootFbBytes >= st.bootFbStride * st.height) {
        constexpr uint32_t kStage2AltCtxHandle = 0xD000B001U;
        constexpr uint32_t kStage2AltInstOff   = 0x2040U;
        dispInstMemWriteCtxDma(st.dispInstVirt, kStage2AltInstOff,
                               st.bootFbPhys, st.bootFbBytes, false, false);
        dispInstMemBindHash(st.dispInstVirt, st.dceRmClient, kStage2AltCtxHandle,
                            kStage2AltInstOff, kDispChnNumWin0);
        dispInstMemBindHash(st.dispInstVirt, 0U, kStage2AltCtxHandle,
                            kStage2AltInstOff, kDispChnNumWin0);
        dmaCleanPoC(st.dispInstVirt, kDispInstMemBytes);

        auto waitBootFlip = [&](uint32_t wantCtx) -> bool {
            const uint64_t dl = nowUs() + 50000ULL;
            while (nowUs() < dl) {
                if (st.win0NotifActive) {
                    if (stage2BackendPollLatched(&st, nullptr)) return true;
                    // Tight 25us poll near LOADV (~1.7 scanlines) to measure exact hardware loadvLine.
                    IODelay(25U);
                    continue;
                } else {
                    const uint32_t g = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x04U);
                    const uint32_t a = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + 0x240U);
                    if (g == st.lastPresentedPut && a == wantCtx) {
                        IOSleep(17); // Wait 1 full frame before VBlank worker starts
                        return true;
                    }
                }
                IOSleep(1);
            }
            return false;
        };

        const uint64_t tAlt = nowUs();
        bool altLatched = false;
        if (stage2SubmitWin0Flip(st, kStage2AltCtxHandle, static_cast<uint32_t>(st.bootFbStride), true)) {
            altLatched = waitBootFlip(kStage2AltCtxHandle);
        }
        const uint64_t altLatUs = nowUs() - tAlt;
        const uint32_t altAssy  = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x240U);
        const uint32_t altArmed = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + 0x240U);
        const uint32_t altLine  = mmioRead32(&st.dispMmio, udispWinAssy(0U) + kNvc67eGetLine) & 0xFFFFU;

        // Immediately restore boot handle (0xD000B000).
        const uint64_t tRest = nowUs();
        bool restLatched = false;
        if (stage2SubmitWin0Flip(st, kStage2BootCtxHandle, static_cast<uint32_t>(st.bootFbStride), true)) {
            restLatched = waitBootFlip(kStage2BootCtxHandle);
        }
        const uint64_t restLatUs = nowUs() - tRest;
        const uint32_t restArmed = mmioRead32(&st.dispMmio, udispWinAssy(0U) + 0x800U + 0x240U);
        const uint32_t restLine  = mmioRead32(&st.dispMmio, udispWinAssy(0U) + kNvc67eGetLine) & 0xFFFFU;
        if (st.win0NotifActive && altLatched && restLatched && restLine < 16384U) {
            st.stage2LoadvLine = restLine;
            st.stage2LoadvLineMeasured = true;
        }
        IOLog("orin-disp: Stage2 A->B->A HW-FLIP alt=%u(asy=0x%08x arm=0x%08x %lluus line=%u) restore=%u(arm=0x%08x %lluus line=%u) loadvLine=%u\n",
              altLatched ? 1U : 0U, altAssy, altArmed, static_cast<unsigned long long>(altLatUs), altLine,
              restLatched ? 1U : 0U, restArmed, static_cast<unsigned long long>(restLatUs), restLine,
              st.stage2LoadvLine);

        // Read live HEAD raster blanking boundaries from NVC67D CORE ARMED and prove
        // VBlank-gated BEGIN_MODE_IMMEDIATE completes tear-free (<500us, before active start).
        const uint32_t hOff = kUdispCoreArmed + activeHead * 0x400U;
        const uint32_t rSz  = mmioRead32(&st.dispMmio, hOff + 0x2064U);
        const uint32_t rBe  = mmioRead32(&st.dispMmio, hOff + 0x206CU);
        const uint32_t rBs  = mmioRead32(&st.dispMmio, hOff + 0x2070U);
        const uint32_t vTot = (rSz >> 16) & 0x7FFFU;
        const uint32_t vBe  = (rBe >> 16) & 0x7FFFU;
        const uint32_t vBs  = (rBs >> 16) & 0x7FFFU;
        if (vTot >= 260U && vBs > vBe && vBs < vTot) {
            st.stage2ActiveStartLine = vBe + 1U;
            st.stage2VfpStartLine = vBs + 1U;
        }
        unsigned immOpt = 0U;
        PE_parse_boot_argn("orin-disp-vblank-imm", &immOpt, sizeof(immOpt));
        st.stage2VblankImmReady = false;
        if (immOpt != 0U && st.win0NotifActive && altLatched && restLatched) {
            // Wait for dark VBlank (VBP lines 5..30, strictly before active line 41),
            // then prove IMMEDIATE completes in <600us inside dark VBlank (tear-free).
            const uint64_t waitDl = nowUs() + 25000ULL;
            while (nowUs() < waitDl) {
                const uint32_t cl = mmioRead32(&st.dispMmio, udispWinAssy(0U) + kNvc67eGetLine) & 0xFFFFU;
                if (cl >= st.stage2VfpStartLine || (cl + 10U < st.stage2ActiveStartLine)) break;
                IODelay(20U);
            }
            const uint32_t immSubL = mmioRead32(&st.dispMmio, udispWinAssy(0U) + kNvc67eGetLine) & 0xFFFFU;
            const uint64_t immT0 = nowUs();
            bool immDone = false;
            if (stage2SubmitWin0Flip(st, kStage2AltCtxHandle, static_cast<uint32_t>(st.bootFbStride), false /*IMMEDIATE*/)) {
                const uint64_t immDl = nowUs() + 20000ULL;
                while (nowUs() < immDl) {
                    if (stage2BackendPollLatched(&st, nullptr)) { immDone = true; break; }
                    IODelay(20U);
                }
            }
            const uint64_t immLatUs = nowUs() - immT0;
            const uint32_t immLatL = mmioRead32(&st.dispMmio, udispWinAssy(0U) + kNvc67eGetLine) & 0xFFFFU;
            // NVC67E_GET_LINE jumps from VBP (~18) to precomp spool-up line (~46) right at VBlank exit.
            const bool inBlank = (immLatL >= st.stage2VfpStartLine || immLatL <= st.stage2ActiveStartLine + 12U);
            st.stage2VblankImmReady = (immDone && immLatUs < 600ULL && inBlank);
            IOLog("orin-disp: Stage2 VBLANK-IMM proof ok=%u ready=%u sub=%u->lat=%u lat=%lluus (vfp=%u act=%u)\n",
                  immDone ? 1U : 0U, st.stage2VblankImmReady ? 1U : 0U,
                  immSubL, immLatL, static_cast<unsigned long long>(immLatUs),
                  st.stage2VfpStartLine, st.stage2ActiveStartLine);
            // Restore boot handle via normal NON_TEARING flip.
            if (stage2SubmitWin0Flip(st, kStage2BootCtxHandle, static_cast<uint32_t>(st.bootFbStride), true)) {
                (void)waitBootFlip(kStage2BootCtxHandle);
            }
        }

        // Reset boot-probe latch stats so runtime telemetry only tracks live WindowServer flips.
        st.latchTotalUs = 0ULL;
        st.latchSamples = 0ULL;
        st.latchMinUs = UINT64_MAX;
        st.latchMaxUs = 0ULL;
        st.latchLateCount = 0ULL;
        st.prevFlipSubmitUs = 0ULL;
        st.activeFlipDtSumUs = 0ULL;
        st.activeFlipSamples = 0ULL;
    }

    if (selfLatched && st.flipMode == 1U && &native_dpu_register_backend) {
        if (st.smmuMode != 0U && !initStage2SmmuIso(st)) {
            IOLog("orin-disp: Stage2 smmu_iso unavailable/unproven -> keeping clean GOP copy\n");
            return false;
        }
        st.stage2FlipActive = true;
        __builtin_memset(&st.backendOps, 0, sizeof(st.backendOps));
        st.backendOps.abiVersion   = native_dpu::kBackendAbiVersion;
        st.backendOps.structSize   = static_cast<uint32_t>(sizeof(NativeDpuBackendOps));
        st.backendOps.capabilities = native_dpu::kCapNoLegacyMdp |
                                     native_dpu::kCapFastFlip |
                                     (st.stage2CursorReady ? kOrinCapHwCursor : 0ULL);
        st.backendOps.name         = "Tegra234-NVDisplay-Win0";
        st.backendOps.context      = &st;
        st.backendOps.start        = stage2BackendStart;
        st.backendOps.stop         = stage2BackendStop;
        st.backendOps.canScanout   = stage2BackendCanScanout;
        st.backendOps.present      = stage2BackendPresent;
        st.backendOps.pollLatched  = stage2BackendPollLatched;
        st.backendOps.querySurfaceFences = stage2BackendQuerySurfaceFences;
        stage2AssignMoveCursor(&st.backendOps, st.stage2CursorReady ? stage2MoveCursor : nullptr, 0);
        const int rc = native_dpu_register_backend(&st.backendOps);
        IOLog("orin-disp: Stage2 native_dpu_register_backend rc=%d caps=0x%llx smmu=%u curs=%u\n",
              rc, static_cast<unsigned long long>(st.backendOps.capabilities),
              st.stage2SmmuActive ? 1U : 0U, st.stage2CursorReady ? 1U : 0U);
        if (rc != 0) st.stage2FlipActive = false;
    }
    return selfLatched;
}

static bool startDceR5HardwareVblank(OrinDisplayState &st, uint32_t dceSs0) {
    using namespace orin_dce;

    if ((dceSs0 & kSemaBootComplete) == 0U || (dceSs0 & kSemaHalted) != 0U) {
        IOLog("orin-disp: DCE R5 not ready (ss0=0x%08x); keeping SW timer\n", dceSs0);
        return false;
    }
    if (!st.smmuNisoRep.valid || !st.smmuNisoRep.clientPdBypass) {
        IOLog("orin-disp: SMMU_NISO0 not in bypass (valid=%u pd=%u); skipping DCE bootstrap\n",
              st.smmuNisoRep.valid ? 1U : 0U, st.smmuNisoRep.clientPdBypass ? 1U : 0U);
        return false;
    }

    constexpr DceIpcRegionLayout layout = computeDceIpcLayout();
    // Allocate 64 KiB physically contiguous, 64 KiB-aligned, <40-bit DMA buffer for DCE AST.
    const IOOptionBits ivcOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
                                 static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                                 static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
    st.dceIvcDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, ivcOpts, layout.astSizePow2, 0x000000FFFFFF0000ULL);
    if (!st.dceIvcDesc) {
        IOLog("orin-disp: DCE IVC DMA alloc (%u B) failed\n", layout.astSizePow2);
        return false;
    }
    if (st.dceIvcDesc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        IOLog("orin-disp: DCE IVC DMA prepare failed\n");
        OSSafeReleaseNULL(st.dceIvcDesc);
        return false;
    }
    IOByteCount segLen = 0U;
    st.dceIvcPhys = static_cast<uint64_t>(st.dceIvcDesc->getPhysicalSegment(0U, &segLen, kIOMemoryMapperNone));
    st.dceIvcVirt = static_cast<uint8_t *>(st.dceIvcDesc->getBytesNoCopy());
    if (!st.dceIvcVirt || segLen < layout.astSizePow2 || (st.dceIvcPhys & 0xFFFFULL) != 0ULL || (st.dceIvcPhys >> 40) != 0ULL) {
        IOLog("orin-disp: DCE IVC DMA bad segment phys=0x%llx len=%llu\n",
              static_cast<unsigned long long>(st.dceIvcPhys), static_cast<unsigned long long>(segLen));
        st.dceIvcDesc->complete(kIODirectionInOut);
        OSSafeReleaseNULL(st.dceIvcDesc);
        return false;
    }

    st.dceAdminCh.init(st.dceIvcVirt, st.dceIvcPhys, layout.admin);
    st.dceDispRmCh.init(st.dceIvcVirt, st.dceIvcPhys, layout.disprm);
    st.dceRmNotifyCh.init(st.dceIvcVirt, st.dceIvcPhys, layout.rmNotify);
    dmaCleanInvPoC(st.dceIvcVirt, layout.astSizePow2);

    if (!st.dceHspMmio.mapRange(kDceBasePhys + kHspBaseOff, kHspSpanBytes)) {
        IOLog("orin-disp: failed to map DCE HSP @0x%llx\n",
              static_cast<unsigned long long>(kDceBasePhys + kHspBaseOff));
        return false;
    }

    // Enable CCPLEX HSP receive mailboxes (IRQ=7, ADMIN=4, DISPRM=0, RM_NOTIFY=3) and attach INTID 409.
    dceHspEnableRxMbox(st, kMboxIrq);
    dceHspEnableRxMbox(st, kMboxFromDceAdmin);
    dceHspEnableRxMbox(st, kMboxFromDceRm);
    dceHspEnableRxMbox(st, kMboxFromDceRmEvent);

    uint32_t rb = 0U;
    uint64_t router = 0ULL;
    const IOReturn irc = armcpu_spi_attach(kDceIntidCcplex, false, orinDceHspIsr, &st, &rb, &router);
    IOLog("orin-disp: DCE HSP INTID %u attach rc=0x%x rb=0x%x router=0x%llx ivcPa=0x%llx sz=%u\n",
          kDceIntidCcplex, static_cast<unsigned>(irc), rb, static_cast<unsigned long long>(router),
          static_cast<unsigned long long>(st.dceIvcPhys), layout.astSizePow2);

    // 1. Run 14-step HSP bootstrap + LOCK (dce-bootstrap.c)
    const DceBootstrapPlan plan = buildBootstrapPlan(kSidDce, st.dceIvcPhys, layout.astSizePow2, st.dceAdminCh);
    for (uint32_t i = 0U; i < plan.count; ++i) {
        uint32_t resp = 0U;
        if (!dceBootCmdSync(st, plan.cmds[i], &resp)) {
            IOLog("orin-disp: DCE boot step %u/%u (cmd=0x%08x) FAILED resp=0x%08x\n",
                  i, plan.count, plan.cmds[i], resp);
            return false;
        }
        if (i == 0U || i == 10U) {
            IOLog("orin-disp: DCE boot step %u ok resp=0x%08x\n", i, resp);
        }
    }
    uint32_t lockResp = 0U;
    if (!dceBootCmdSync(st, encodeBootCmd(kBootCmdLock), &lockResp)) {
        IOLog("orin-disp: DCE boot LOCK failed resp=0x%08x\n", lockResp);
        return false;
    }
    IOLog("orin-disp: DCE HSP bootstrap + LOCK complete (irqs=%llu)\n",
          static_cast<unsigned long long>(__atomic_load_n(&st.dceHspIrqCount, __ATOMIC_RELAXED)));

    // 2. Reset Admin IVC channel and run Admin sequence (VERSION, IPC_CREATE x2, RM_BOOTSTRAP)
    if (!dceResetIvcChannel(st, st.dceAdminCh, kMboxToDceAdmin, kMboxFromDceAdmin, 500U)) {
        IOLog("orin-disp: DCE Admin IVC reset timeout\n");
        return false;
    }

    DceAdminIpcCmd acmd = {};
    DceAdminIpcResp aresp = {};
    acmd.cmd = kAdminCmdVersion;
    if (!dceAdminRpc(st, acmd, aresp)) {
        IOLog("orin-disp: DCE ADMIN_VERSION failed err=0x%x\n", aresp.error);
        return false;
    }
    IOLog("orin-disp: DCE ADMIN_VERSION ok fw_ver=0x%x\n", aresp.args.version);

    __builtin_memset(&acmd, 0, sizeof(acmd));
    acmd.cmd = kAdminCmdGetFwVersion;
    if (dceAdminRpc(st, acmd, aresp)) {
        const auto &fv = aresp.args.fwVersion;
        IOLog("orin-disp: DCE FW_VER boot=%u admin=%u drvHdr=%u core=%u fw=%u.%u.%u.%u gcid=0x%x rtos=%u.%u\n",
              fv.bootstrapInterface, fv.adminInterface, fv.driverHeaders, fv.coreInterface,
              fv.fwVersion[0], fv.fwVersion[1], fv.fwVersion[2], fv.fwVersion[3],
              fv.gcidRevision, fv.safertosMajor, fv.safertosMinor);
    }

    // Create DISPRM & RM_NOTIFY IVC channels on DCE
    __builtin_memset(&acmd, 0, sizeof(acmd));
    acmd.cmd = kAdminCmdIpcCreate;
    acmd.args.ipcCreate.type = kDceIpcTypeDispRm;
    acmd.args.ipcCreate.rdIova = st.dceDispRmCh.txIova;
    acmd.args.ipcCreate.wrIova = st.dceDispRmCh.rxIova;
    acmd.args.ipcCreate.fsize = st.dceDispRmCh.frameSz;
    acmd.args.ipcCreate.nFrames = st.dceDispRmCh.nframes;
    if (!dceAdminRpc(st, acmd, aresp)) {
        IOLog("orin-disp: DCE IPC_CREATE(DISPRM) failed err=0x%x\n", aresp.error);
        return false;
    }
    if (!dceResetIvcChannel(st, st.dceDispRmCh, kMboxToDceRm, kMboxFromDceRm, 500U)) {
        IOLog("orin-disp: DCE DISPRM IVC reset timeout\n");
        return false;
    }

    __builtin_memset(&acmd, 0, sizeof(acmd));
    acmd.cmd = kAdminCmdIpcCreate;
    acmd.args.ipcCreate.type = kDceIpcTypeRmNotify;
    acmd.args.ipcCreate.rdIova = st.dceRmNotifyCh.txIova;
    acmd.args.ipcCreate.wrIova = st.dceRmNotifyCh.rxIova;
    acmd.args.ipcCreate.fsize = st.dceRmNotifyCh.frameSz;
    acmd.args.ipcCreate.nFrames = st.dceRmNotifyCh.nframes;
    if (!dceAdminRpc(st, acmd, aresp)) {
        IOLog("orin-disp: DCE IPC_CREATE(RM_NOTIFY) failed err=0x%x\n", aresp.error);
        return false;
    }
    if (!dceResetIvcChannel(st, st.dceRmNotifyCh, kMboxToDceRmEventNotify, kMboxFromDceRmEvent, 500U)) {
        IOLog("orin-disp: DCE RM_NOTIFY IVC reset timeout\n");
        return false;
    }

    // Mirror dce_start_admin_seq(): register DCE trace log buffer BEFORE RM_BOOTSTRAP.
    st.dceLogBytes = 65536U;
    st.dceLogDesc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, ivcOpts, st.dceLogBytes, 0x000000FFFFFF0000ULL);
    if (st.dceLogDesc && st.dceLogDesc->prepare(kIODirectionInOut) == kIOReturnSuccess) {
        IOByteCount logSeg = 0U;
        st.dceLogPhys = static_cast<uint64_t>(st.dceLogDesc->getPhysicalSegment(0U, &logSeg, kIOMemoryMapperNone));
        st.dceLogVirt = static_cast<uint8_t *>(st.dceLogDesc->getBytesNoCopy());
        if (st.dceLogVirt && logSeg >= st.dceLogBytes && (st.dceLogPhys >> 40) == 0ULL) {
            __builtin_memset(st.dceLogVirt, 0, st.dceLogBytes);
            dmaCleanInvPoC(st.dceLogVirt, st.dceLogBytes);
            __builtin_memset(&acmd, 0, sizeof(acmd));
            acmd.cmd = kAdminCmdSetLogging;
            acmd.args.log.setLogInfo.flags    = kAdminLogFlSetIova | kAdminLogFlSetLvl;
            acmd.args.log.setLogInfo.iova     = st.dceLogPhys;
            acmd.args.log.setLogInfo.buffSize = st.dceLogBytes;
            acmd.args.log.setLogInfo.logLevel = 0xFFFFFFFFU;
            acmd.args.log.setLogInfo.streamId = kSidDce;
            const bool logOk = dceAdminRpc(st, acmd, aresp);
            IOLog("orin-disp: DCE SET_LOGGING ok=%u err=0x%x pa=0x%llx sz=%u\n",
                  logOk ? 1U : 0U, aresp.error,
                  static_cast<unsigned long long>(st.dceLogPhys), st.dceLogBytes);
        }
    }

    __builtin_memset(&acmd, 0, sizeof(acmd));
    acmd.cmd = kAdminCmdRmBootstrap;
    if (!dceAdminRpc(st, acmd, aresp, 2000U)) {
        IOLog("orin-disp: DCE RM_BOOTSTRAP failed err=0x%x\n", aresp.error);
        dceDumpTraceLog(st, "rm_boot_fail");
        return false;
    }
    IOLog("orin-disp: DCE ADMIN + RM_BOOTSTRAP complete!\n");
    IOSleep(50); // Allow DCE SafeRTOS RM task to finish init before first DISPRM RPC

    // 3. DCE RM Init -> Alloc Root/Device/Subdevice/DispCommon -> Scanline check -> Alloc NV0092_RG_LINE_CALLBACK
    uint8_t *rpcBuf = st.dceRpcBuf;
    const uint32_t rpcCap = static_cast<uint32_t>(sizeof(st.dceRpcBuf));
    uint32_t rxLen = 0U;
    uint32_t txLen = buildDceRmInitRpc(rpcBuf, rpcCap, true, 0U, 0U, 0U);
    if (!dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen, 5000U)) {
        const auto *hdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
        IOLog("orin-disp: DCE_RM_INIT(len=%u) failed result=0x%x rxLen=%u\n", txLen, hdr->rpcResult, rxLen);
        dceDumpTraceLog(st, "rm_init_fail");
        return false;
    }
    const auto *initOut = reinterpret_cast<const RpcDceRmInitPayload *>(rpcBuf + sizeof(RpcMessageHeader));
    const uint32_t hInternalClient = initOut->hInternalClient;
    IOLog("orin-disp: DCE_RM_INIT ok hInternalClient=0x%08x\n", hInternalClient);

    // Allocate a dedicated NV01_ROOT client (mirrors rmapiutilAllocClientAndDeviceHandles);
    // fall back to hInternalClient if root allocation is rejected.
    uint32_t newClient = 0xC1D00001U;
    txLen = buildGspRmAllocRpc(rpcBuf, rpcCap, newClient, newClient,
                               newClient, kNvClassRoot, &newClient, sizeof(newClient));
    if (dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen)) {
        st.dceRmClient = newClient;
        IOLog("orin-disp: RM_ALLOC NV01_ROOT ok hClient=0x%08x\n", st.dceRmClient);
    } else {
        st.dceRmClient = hInternalClient;
        const auto *hdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
        IOLog("orin-disp: RM_ALLOC NV01_ROOT res=0x%x; reusing hInternalClient=0x%08x\n",
              hdr->rpcResult, st.dceRmClient);
    }

    Nv0080AllocParams devParams = {};
    devParams.deviceId = 0U;
    devParams.hClientShare = st.dceRmClient;
    txLen = buildGspRmAllocRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmClient,
                               st.dceRmDevice, kNvClassDevice0, &devParams, sizeof(devParams));
    if (!dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen)) {
        const auto *hdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
        IOLog("orin-disp: RM_ALLOC Device(0x80) failed res=0x%x\n", hdr->rpcResult);
        return false;
    }

    Nv2080AllocParams subParams = {};
    txLen = buildGspRmAllocRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmDevice,
                               st.dceRmSubdevice, kNvClassSubdevice0, &subParams, sizeof(subParams));
    if (!dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen)) {
        const auto *hdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
        IOLog("orin-disp: RM_ALLOC Subdevice(0x2080) failed res=0x%x\n", hdr->rpcResult);
        return false;
    }

    txLen = buildGspRmAllocRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmDevice,
                               st.dceRmDispCommon, kNvClassDispCommon, nullptr, 0U);
    if (!dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen)) {
        const auto *hdr = reinterpret_cast<const RpcMessageHeader *>(rpcBuf);
        IOLog("orin-disp: RM_ALLOC DispCommon(0x73) failed res=0x%x\n", hdr->rpcResult);
        return false;
    }

    // Query static display info & active scanline across heads 0..1 to pick active head.
    Nv2080DispStaticInfoParams staticInfo = {};
    txLen = buildGspRmControlRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmSubdevice,
                                 kCtrlDispGetStaticInfo, &staticInfo, sizeof(staticInfo));
    if (dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen) &&
        rxLen >= sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader) + sizeof(staticInfo)) {
        __builtin_memcpy(&staticInfo, rpcBuf + sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader), sizeof(staticInfo));
        IOLog("orin-disp: DCE StaticInfo feHwSysCap=0x%08x winMask=0x%x heads=%u chns=%u\n",
              staticInfo.feHwSysCap, staticInfo.windowPresentMask, staticInfo.numHeads, staticInfo.numDispChannels);
    }

    uint32_t activeHead = 0U;
    for (uint32_t h = 0U; h < 2U; ++h) {
        Nv0073GetScanlineParams sp0 = {};
        sp0.head = h;
        txLen = buildGspRmControlRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmDispCommon,
                                     kCtrlDispGetScanline, &sp0, sizeof(sp0));
        uint32_t line0 = 0xFFFFFFFFU, line1 = 0xFFFFFFFFU;
        if (dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen) &&
            rxLen >= sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader) + sizeof(sp0)) {
            __builtin_memcpy(&sp0, rpcBuf + sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader), sizeof(sp0));
            line0 = sp0.currentScanline;
        }
        IODelay(200U);
        Nv0073GetScanlineParams sp1 = {};
        sp1.head = h;
        txLen = buildGspRmControlRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmDispCommon,
                                     kCtrlDispGetScanline, &sp1, sizeof(sp1));
        if (dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen) &&
            rxLen >= sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader) + sizeof(sp1)) {
            __builtin_memcpy(&sp1, rpcBuf + sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader), sizeof(sp1));
            line1 = sp1.currentScanline;
        }
        IOLog("orin-disp: DCE head%u scanline=%u->%u\n", h, line0, line1);
        if (line0 != 0xFFFFFFFFU && line1 != 0xFFFFFFFFU && line0 != line1) {
            activeHead = h;
        }
    }

    // Query supported display classes (Stage 2 readiness: C670/C67E/C67A).
    {
        struct ClassListReq {
            uint32_t numClasses;
            uint32_t classList[200];
        } clReq = {};
        txLen = buildGspRmControlRpc(rpcBuf, rpcCap, st.dceRmClient, st.dceRmDevice,
                                     kCtrlGpuGetClasslistV2, &clReq, sizeof(clReq));
        if (dceRmRpcSync(st, rpcBuf, txLen, rpcCap, &rxLen) &&
            rxLen >= sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader) + sizeof(uint32_t)) {
            __builtin_memcpy(&clReq, rpcBuf + sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader),
                             sizeof(clReq) < (rxLen - sizeof(RpcMessageHeader) - sizeof(RpcGspRmControlHeader))
                                 ? sizeof(clReq)
                                 : (rxLen - sizeof(RpcMessageHeader) - sizeof(RpcGspRmControlHeader)));
            uint32_t hasC670 = 0U, hasC67E = 0U, hasC67A = 0U;
            const uint32_t cnt = (clReq.numClasses <= 200U) ? clReq.numClasses : 200U;
            for (uint32_t i = 0U; i < cnt; ++i) {
                if (clReq.classList[i] == kNvClassDispC670) hasC670 = 1U;
                if (clReq.classList[i] == kNvClassWinC67E)  hasC67E = 1U;
                if (clReq.classList[i] == kNvClassCursC67A) hasC67A = 1U;
            }
            IOLog("orin-disp: DCE ClassList num=%u has(C670=%u C67E=%u C67A=%u)\n",
                  clReq.numClasses, hasC670, hasC67E, hasC67A);
        }
    }

    // On Tegra234 DCE FW 82.0.3.0, NV0092_RG_LINE_CALLBACK & 0x20800a4d are not compiled
    // into DCE RM (NV_ERR_NOT_SUPPORTED=0x56), while NV0073_CTRL_CMD_SYSTEM_GET_SCANLINE
    // runs cleanly over DCE HSP INTID 409 at ~280 us RTT. Lock GopFramebuffer to exact
    // physical panel VPLL0 hardware VBlank via DceScanlineVblankPll (0 ppm drift, ~2-3 RPC/frame)!
    st.dceActiveHead = activeHead;
    st.dceVblankActive = true;
    st.hwReady = true;
    __atomic_store_n(&orin_disp_active_head, activeHead, __ATOMIC_RELEASE);
    __atomic_store_n(&orin_disp_vblank_mode, 3U, __ATOMIC_RELEASE);

    // Quick 40ms self-check across >=2 hardware VBlanks before handing off to WindowServer.
    st.dceVblankPll.reset(st.height, st.hz);
    uint32_t probeVbs = 0U;
    uint32_t sampleLine = 0U;
    if (dceReadScanline(st, activeHead, &sampleLine)) {
        st.dceVblankPll.observe(sampleLine, nowUs());
    }
    const uint64_t checkDeadline = nowUs() + 45000ULL;
    while (nowUs() < checkDeadline && probeVbs < 2U) {
        uint32_t cl = 0U;
        if (!dceReadScanline(st, activeHead, &cl)) break;
        const bool f = st.dceVblankPll.observe(cl, nowUs());
        if (f) ++probeVbs;
        const uint32_t w = st.dceVblankPll.nextWaitUs(cl, f);
        if (w > 2200U) IOSleep((w - 1400U) / 1000U);
        else IODelay(w > 500U ? 300U : 150U);
    }
    IOLog("orin-disp: DCE R5 HW Scanline-Locked VBlank READY head=%u selfCheckVbs=%u period=%uus vtotal=%u hspIrqs=%llu\n",
          activeHead, probeVbs, st.dceVblankPll.measuredPeriodUs, st.dceVblankPll.vtotal,
          static_cast<unsigned long long>(__atomic_load_n(&st.dceHspIrqCount, __ATOMIC_RELAXED)));

    // Optional Stage 2 zero-copy page flip / NVC67A cursor bringup BEFORE spawning VBlank thread
    // so DCE RM RPCs are strictly serialized with zero lock contention.
    if (st.flipMode != 0U || st.cursorMode != 0U) {
        startDceStage2Scanout(st, activeHead);
    }

    // Start dedicated scanline-locked VBlank worker thread for WindowServer.
    if (!st.dceWorkerStarted) {
        st.dceWorkerStarted = true;
        thread_t thr = THREAD_NULL;
        if (kernel_thread_start(orinDispDceVblankThread, &st, &thr) == KERN_SUCCESS && thr != THREAD_NULL) {
            thread_deallocate(thr);
        } else {
            st.dceWorkerStarted = false;
            st.dceVblankActive = false;
            st.hwReady = false;
            IOLog("orin-disp: failed to start DCE HW VBlank thread\n");
            return false;
        }
    }
    return true;
}

} // namespace orin_disp_drv

extern "C" void orin_display_probe(uint32_t width, uint32_t height,
                                   uint64_t fbPhys, uint64_t fbBytes, uint64_t fbStride) {
    using namespace orin_disp;
    using namespace orin_disp_drv;

    OrinDisplayState &st = gOrinDisp;
    if (st.probed) return;
    st.probed = true;
    st.width = width ? width : 1920U;
    st.height = height ? height : 1080U;
    st.bootFbPhys = fbPhys;
    st.bootFbBytes = fbBytes;
    st.bootFbStride = fbStride;

    unsigned hz = 60U;
    PE_parse_boot_argn("vsync", &hz, sizeof(hz));
    st.hz = (hz >= 24U && hz <= 240U) ? hz : 60U;

    unsigned mode = 0U;
    PE_parse_boot_argn("orin-hw-vblank", &mode, sizeof(mode));
    st.bootMode = mode;

    unsigned alwaysTrack = (mode == 5U) ? 1U : 0U;
    PE_parse_boot_argn("orin-hw-vblank-always", &alwaysTrack, sizeof(alwaysTrack));
    st.dceAlwaysTrack = (alwaysTrack != 0U);

    unsigned flipMode = 0U;
    PE_parse_boot_argn("orin-disp-flip", &flipMode, sizeof(flipMode));
    st.flipMode = flipMode;

    unsigned smmuMode = 0U;
    PE_parse_boot_argn("orin-disp-smmu", &smmuMode, sizeof(smmuMode));
    st.smmuMode = smmuMode;

    unsigned cursorMode = 0U;
    PE_parse_boot_argn("orin-hw-cursor", &cursorMode, sizeof(cursorMode));
    st.cursorMode = cursorMode;

    unsigned probeMask = kProbeAllSafe;
    PE_parse_boot_argn("orin-hw-vblank-probe", &probeMask, sizeof(probeMask));

    unsigned evtPrefRaw = 0U;
    PE_parse_boot_argn("orin-hw-vblank-evt", &evtPrefRaw, sizeof(evtPrefRaw));
    const VblankEventChoice evtPref = (evtPrefRaw <= 3U)
        ? static_cast<VblankEventChoice>(evtPrefRaw) : VblankEventChoice::Auto;

    if (mode == 0U) {
        return;
    }

    IOLog("orin-disp: probe begin mode=%u always=%u flip=%u smmu=%u curs=%u probeMask=0x%x %ux%u@%uHz\n",
          mode, st.dceAlwaysTrack ? 1U : 0U, st.flipMode, st.smmuMode, st.cursorMode, probeMask,
          st.width, st.height, st.hz);

    // Step 1: Read-only SMMU_ISO, SMMU_NISO0, and DCE HSP boot-complete inspection
    // (all outside display@13800000 CBB firewall).
    uint32_t dceSs0 = 0xFFFFFFFFU;
    if ((probeMask & kProbeSmmuDce) != 0U) {
        if (st.smmuIsoMmio.mapRange(kSmmuIsoBase, kSmmuMapBytes)) {
            const MmioOps isoIo = {&st.smmuIsoMmio, mmioRead32, nullptr, nullptr, nullptr};
            st.smmuIsoRep = inspectSmmu500Sid(isoIo, kSidIsoNvdisplay);
            orin_disp_smmu_iso_s2cr = st.smmuIsoRep.sidMatched ? st.smmuIsoRep.matchedS2cr : 0xFFFFFFFEU;
            st.smmuIsoMmio.unmap();
        }
        if (st.smmuNisoMmio.mapRange(kSmmuNiso0Base, kSmmuMapBytes)) {
            const MmioOps nisoIo = {&st.smmuNisoMmio, mmioRead32, nullptr, nullptr, nullptr};
            st.smmuNisoRep = inspectSmmu500Sid(nisoIo, kSidNisoNvdisplay);
            st.smmuDceRep  = inspectSmmu500Sid(nisoIo, kSidDce);
            st.smmuNisoMmio.unmap();
        }
        // Map DCE HSP block (0x0D950000..0x0D9AFFFF, 384 KiB) for read-only IE1/IR/SM0/SM4/SM6/SM7/SS0 check.
        if (st.dceSsMmio.mapRange(kDceMmioBase + 0x150000ULL, 0x60000ULL)) {
            st.dceHspIe1 = mmioRead32(&st.dceSsMmio, 0x00104U); // hsp_int_ie1 (0x150104)
            st.dceHspIr  = mmioRead32(&st.dceSsMmio, 0x00304U); // hsp_int_ir  (0x150304)
            st.dceHspSm0 = mmioRead32(&st.dceSsMmio, 0x10000U); // hsp_sm0     (0x160000)
            st.dceHspSm4 = mmioRead32(&st.dceSsMmio, 0x30000U); // hsp_sm4     (0x180000)
            st.dceHspSm6 = mmioRead32(&st.dceSsMmio, 0x40000U); // hsp_sm6     (0x190000)
            st.dceHspSm7 = mmioRead32(&st.dceSsMmio, 0x48000U); // hsp_sm7     (0x198000)
            dceSs0       = mmioRead32(&st.dceSsMmio, 0x50000U); // hsp_ss0     (0x1A0000)
            st.dceSsMmio.unmap();
        }
        IOLog("orin-disp: smmu+dce ok dceSs0=0x%08x ie1=0x%08x ir=0x%08x sm6=0x%08x sm7=0x%08x iso_s2cr=0x%08x\n",
              dceSs0, st.dceHspIe1, st.dceHspIr, st.dceHspSm6, st.dceHspSm7,
              static_cast<unsigned>(orin_disp_smmu_iso_s2cr));
    }

    const uint32_t dispProbeBits = probeMask & (kProbeFeSwCaps | kProbeUdispUser | kProbeRgDpca | kProbeRmIntr);
    if (dispProbeBits == 0U) {
        logProbeDiagnostics(st, fbPhys, fbBytes, fbStride, dceSs0, probeMask);
        return;
    }

    if (!st.dispMmio.mapRange(kNvdisplayMmioBase, kNvdisplayMmioSize)) {
        IOLog("orin-disp: failed to map display@0x%llx\n",
              static_cast<unsigned long long>(kNvdisplayMmioBase));
        return;
    }

    const MmioOps dispIo = {&st.dispMmio, mmioRead32, mmioWrite32, mmioBarrier, mmioDelayUs};
    st.probeSnap = probeNvdisplayReadOnly(dispIo, dispProbeBits);
    orin_disp_core_status = st.probeSnap.swSysCap;

    logProbeDiagnostics(st, fbPhys, fbBytes, fbStride, dceSs0, probeMask);

    if (mode == 4U) {
        IOLog("orin-disp: probe-only mode complete; keeping SW timer\n");
        st.dispMmio.unmap();
        return;
    }

    if (mode == 5U) {
        st.dispMmio.unmap();
        if (!startDceR5HardwareVblank(st, dceSs0)) {
            IOLog("orin-disp: DCE R5 HW VBlank bringup incomplete; keeping SW timer fallback\n");
        }
        return;
    }

    if (!st.probeSnap.valid || st.probeSnap.activeHead < 0) {
        IOLog("orin-disp: no active NVDisplay head detected; keeping SW timer fallback\n");
        st.dispMmio.unmap();
        return;
    }

    const uint32_t head = static_cast<uint32_t>(st.probeSnap.activeHead);
    if (!st.vb.init(dispIo, head, st.height, evtPref)) {
        IOLog("orin-disp: VblankController init failed for head %u\n", head);
        st.dispMmio.unmap();
        return;
    }

    orin_disp_active_head = head;
    orin_disp_vblank_evt_bit = st.vb.eventBit;
    st.hwReady = true;

    if (st.bootMode == 1U || st.bootMode == 2U) {
        uint32_t rb = 0U;
        uint64_t router = 0ULL;
        const IOReturn rc = armcpu_spi_attach(kNvdisplayIntid, false, orinDispSpiIsr, &st, &rb, &router);
        st.irqAttached = (rc == kIOReturnSuccess);
        IOLog("orin-disp: head=%u evt=0x%x SPI %u (INTID %u) attach rc=0x%x rb=0x%x router=0x%llx mode=%u\n",
              head, st.vb.eventBit, kNvdisplayGicSpi, kNvdisplayIntid,
              static_cast<unsigned>(rc), rb, static_cast<unsigned long long>(router), st.bootMode);
        if (!st.irqAttached && st.bootMode == 2U) {
            st.hwReady = false;
            st.dispMmio.unmap();
            return;
        }
    } else if (st.bootMode == 3U) {
        IOLog("orin-disp: head=%u RG_DPCA hardware scanline-locked mode requested (RO MMIO)\n", head);
    }
}

extern "C" int orin_display_vblank_register(void (*cb)(void *), void *ctx) {
    using namespace orin_disp_drv;
    OrinDisplayState &st = gOrinDisp;
    const uint32_t calls = __atomic_fetch_add(&orin_disp_vblank_reg_calls, 1U, __ATOMIC_RELAXED) + 1U;
    const int rc = (st.hwReady && cb) ? 0 : -1;
    IOLog("orin-disp: vblank_register #%u cb=%p hwReady=%u mode=%u alwaysTrack=%u rc=%d\n",
          calls, reinterpret_cast<void *>(cb), st.hwReady ? 1U : 0U, st.bootMode,
          st.dceAlwaysTrack ? 1U : 0U, rc);
    if (rc != 0) return -1;
    __atomic_store_n(&st.callbackCtx, ctx, __ATOMIC_RELEASE);
    __atomic_store_n(&st.callback, cb, __ATOMIC_RELEASE);
    startDpcaWorkerIfNeeded(st);
    return 0;
}

extern "C" void orin_display_vblank_arm(bool enable) {
    using namespace orin_disp_drv;
    OrinDisplayState &st = gOrinDisp;
    if (!st.hwReady) return;
    const uint32_t prev = __atomic_exchange_n(&st.armed, enable ? 1U : 0U, __ATOMIC_ACQ_REL);
    __atomic_store_n(&orin_disp_vblank_armed_now, enable ? 1U : 0U, __ATOMIC_RELEASE);
    if (enable) {
        const uint32_t c = __atomic_fetch_add(&orin_disp_vblank_arm_on, 1U, __ATOMIC_RELAXED) + 1U;
        if (prev == 0U && c <= 4U) {
            IOLog("orin-disp: vblank_arm(ON) #%u mode=%u\n", c, st.bootMode);
        }
        if (__atomic_load_n(&st.armedAtUs, __ATOMIC_RELAXED) == 0ULL) {
            __atomic_store_n(&st.armedAtUs, nowUs(), __ATOMIC_RELEASE);
        }
    } else {
        const uint32_t c = __atomic_fetch_add(&orin_disp_vblank_arm_off, 1U, __ATOMIC_RELAXED) + 1U;
        if (prev != 0U && c <= 4U) {
            IOLog("orin-disp: vblank_arm(OFF) #%u mode=%u\n", c, st.bootMode);
        }
    }
    if (st.irqAttached && __atomic_load_n(&st.dpcaActive, __ATOMIC_ACQUIRE) == 0U) {
        st.vb.arm(enable);
    }
}

extern "C" uint64_t orin_display_vblank_last_abs(void) {
    return __atomic_load_n(&orin_disp_vblank_last_abs, __ATOMIC_ACQUIRE);
}

// Stage 2 zero-copy scanout slot mapper:
//   - When orin-disp-smmu=1 enabled smmu_iso Stage-1 translation, ALL slots map via 4 KiB
//     L3 leaf tables at 0x80000000 + slot*0x01000000 (handles scattered 16K IOSurfaces).
//   - Otherwise (default bypass), contiguous <40-bit surfaces use the fast direct path at
//     0xD0000000 | (slot<<20) with both dceRmClient and clientId=0 bound in DISP_INST_MEM;
//     scattered surfaces return 0 cleanly for fallback.
extern "C" uint32_t orin_display_smmu_map(unsigned slot, const uint64_t *pages, unsigned count) {
    using namespace orin_disp_drv;
    using namespace orin_dce;
    OrinDisplayState &st = gOrinDisp;
    if (!st.stage2FlipActive || !st.dispInstVirt || slot >= kScanoutSlots || !pages || count == 0U) {
        return 0U;
    }
    const uint32_t ctxHandle = kStage2SlotCtxBase + slot;
    const uint32_t instOff   = kStage2SlotInstBase + slot * kDispCtxDmaStrideBytes;
    const uint64_t sizeBytes = static_cast<uint64_t>(count) * 4096ULL;

    if (st.stage2SmmuActive && st.smmuL3Virt) {
        uint64_t *slotL3 = st.smmuL3Virt + static_cast<size_t>(slot) * kScanoutSlotMaxPages;
        const uint32_t iova = buildSmmuIsoSlotLeaves(slot, pages, count, slotL3, kScanoutSlotMaxPages);
        if (!iova) {
            return 0U;
        }
        dmaCleanPoC(slotL3, kScanoutSlotMaxPages * sizeof(uint64_t));
        if (!stage2SmmuTlbSync(st)) {
            stage2SmmuRollback(st, "slot-tlb-sync-timeout");
            return 0U;
        }
        const uint32_t gfsr = mmioRead32(&st.smmuIsoMmio, kSmmuGfsr);
        const uint32_t fsr = mmioRead32(&st.smmuIsoMmio, st.smmuCbOff + kSmmuCbFsr);
        if (gfsr != 0U || (fsr & kSmmuCbFsrFaultMask) != 0U) {
            IOLog("orin-disp: Stage2 smmu_iso slot=%u fault gfsr=0x%08x cbFsr=0x%08x\n", slot, gfsr, fsr);
            stage2SmmuRollback(st, "slot-fault");
            return 0U;
        }
        if (!dispInstMemWriteCtxDma(st.dispInstVirt, instOff, iova, sizeBytes, false, false)) {
            return 0U;
        }
        if (!stage2BindCtxDmaBothClients(st.dispInstVirt, st.dceRmClient, ctxHandle, instOff, kDispChnNumWin0)) {
            return 0U;
        }
        dmaCleanPoC(st.dispInstVirt, kDispInstMemBytes);
        st.scanoutSlots[slot] = {pages[0], sizeBytes, ctxHandle, instOff, true};
        if (stage2FlushMode() == 2U) {
            stage2FlushSlotPagesCpu(st, slot);
        }
        return iova;
    }

    const uint64_t basePa = pages[0];
    if (basePa == 0ULL || (basePa & 0xFFULL) != 0ULL || ((basePa + sizeBytes) >> 40) != 0ULL) {
        return 0U;
    }
    for (unsigned i = 1U; i < count; ++i) {
        if (pages[i] != basePa + static_cast<uint64_t>(i) * 4096ULL) {
            const uint64_t nc = __atomic_fetch_add(&orin_disp_stage2_noncontig, 1ULL, __ATOMIC_RELAXED) + 1ULL;
            if (nc <= 2U) {
                IOLog("orin-disp: Stage2 slot=%u non-contiguous at page %u/%u (pa0=0x%llx pa[%u]=0x%llx) -> fallback (enable orin-disp-smmu=1 for S1 scatter)\n",
                      slot, i, count, static_cast<unsigned long long>(basePa), i,
                      static_cast<unsigned long long>(pages[i]));
            }
            return 0U;
        }
    }
    if (!dispInstMemWriteCtxDma(st.dispInstVirt, instOff, basePa, sizeBytes, false, false)) {
        return 0U;
    }
    if (!stage2BindCtxDmaBothClients(st.dispInstVirt, st.dceRmClient, ctxHandle, instOff, kDispChnNumWin0)) {
        return 0U;
    }
    dmaCleanPoC(st.dispInstVirt, kDispInstMemBytes);
    st.scanoutSlots[slot] = {basePa, sizeBytes, ctxHandle, instOff, true};
    return 0xD0000000U | (slot << 20);
}

// Stage 2 NVC67A hardware cursor PIO movement (zero DCE RPC, 2 MMIO writes).
extern "C" bool orin_display_cursor_move(int16_t x, int16_t y) {
    using namespace orin_disp_drv;
    OrinDisplayState &st = gOrinDisp;
    if (!st.stage2CursorReady || !st.dispMmio.base) return false;
    const uint32_t baseOff = udispCursAssy(st.dceActiveHead);
    for (uint32_t spin = 0U; spin < 1000U; ++spin) {
        const uint32_t freeCnt = mmioRead32(&st.dispMmio, baseOff + 0x08U);
        if (freeCnt >= 2U && freeCnt != 0xFFFFFFFFU) break;
        IODelay(1U);
    }
    const uint32_t xy = (static_cast<uint32_t>(static_cast<uint16_t>(x))) |
                        (static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16);
    mmioWrite32(&st.dispMmio, baseOff + 0x208U, xy);    // NVC67A_SET_CURSOR_HOT_SPOT_POINT_OUT(0)
    mmioWrite32(&st.dispMmio, baseOff + 0x200U, 1U);    // NVC67A_UPDATE (RELEASE_ELV_TRUE, LOCK_PIN_NONE)
    __asm__ volatile("dsb sy" ::: "memory");
    return true;
}
