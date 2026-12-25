// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tegra234 NVDisplay (v04_02 / display@13800000), DCE HSP (dce@d800000),
// and ARM SMMU-500 (smmu_iso@10000000, smmu_niso0@12000000) hardware definitions
// and pure-C++ controller logic for Jetson AGX Orin 64G (macos-27.3).
//
// All register offsets and bitfields are verified directly against official
// open-source NVIDIA Tegra234 references in nv-tegra:
//   - tegra234-soc-display-overlay.dtsi & tegra234.dtsi
//   - nv-kernel-display-driver: kern_disp_0402.c, kern_disp_0401.c, kern_disp_0300.c
//   - swref/published/disp/{v03_00,v04_01,v04_02}/dev_disp.h
//   - open-gpu-doc: manuals/ampere/ga102/dev_display_withoffset.ref.txt
//   - open-gpu-doc: classes/display/{clc67a.h,clc67e.h}
//   - linux-nv-oot: drivers/platform/tegra/dce/include/hw/t234/hw_hsp_dce.h
//
// Strictly zero STL, exceptions, RTTI, or floating point (safe in both XNU
// arm64e kernel and Linux host unit tests).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

namespace orin_disp {

// ---------------------------------------------------------------------------
// Tegra234 Physical MMIO Map & GIC Interrupts (tegra234-soc-display-overlay.dtsi)
// ---------------------------------------------------------------------------
static constexpr uint64_t kNvdisplayMmioBase     = 0x13800000ULL;
static constexpr uint64_t kNvdisplayMmioSize     = 0x000F0000ULL; // DT reg size 0xEFFFF rounded to 64 KiB
static constexpr uint32_t kNvdisplayGicSpi       = 416U;
static constexpr uint32_t kNvdisplayIntid        = 32U + kNvdisplayGicSpi; // 448 (Level High)

static constexpr uint64_t kDceMmioBase           = 0x0D800000ULL;
static constexpr uint32_t kDceHspSs0StateOff     = 0x001A0000U; // hw_hsp_dce.h: hsp_ss0_state_r()
static constexpr uint32_t kDceBootCompleteBit    = 1U << 0;     // dce-interface.h: DCE_BOOT_COMPLETE

static constexpr uint64_t kSmmuIsoBase           = 0x10000000ULL;
static constexpr uint64_t kSmmuNiso0Base         = 0x12000000ULL;
static constexpr uint64_t kSmmuMapBytes          = 0x00020000ULL; // GR0 + GR1 (128 KiB)
static constexpr uint64_t kSmmuIsoFullSpan       = 0x01000000ULL; // Full Tegra234 smmu_iso aperture (16 MiB)
static constexpr uint16_t kSidIsoNvdisplay       = 0x01U;         // TEGRA234_SID_ISO_NVDISPLAY (non-coherent)
static constexpr uint16_t kSidNisoNvdisplay      = 0x07U;         // TEGRA234_SID_NVDISPLAY (coherent)
static constexpr uint16_t kSidDce                = 0x08U;         // TEGRA234_SID_DCE

// kdispGetBaseOffset_v04_02() = (0 - DRF_BASE(NV_PDISP)) = -0x00610000.
static constexpr uint32_t kPdispBaseAdjust       = 0x00610000U;
static constexpr uint32_t kMaxHeads              = 4U; // Tegra234 supports up to 4 heads (2 active on Orin)
static constexpr uint32_t kMaxWindows            = 6U; // Orin exposes 6 planes/windows (plane-0..5)

static constexpr inline uint32_t pdispOff(uint32_t gpuReg) {
    return gpuReg - kPdispBaseAdjust;
}

// ---------------------------------------------------------------------------
// NVDisplay Official CPU-RM / T234D Accessible Register Offsets (rel 0x13800000)
// NOTE: Privileged FE priv regs in 0x0000..0x0FFF (FE_INST_MEM, FE_HW_SYS_CAP,
// FE_CHNSTATUS_*) are owned by DCE R5 behind Tegra234 MB2 CBB firewall!
// Never read 0x0000..0x0FFF from CCPLEX (causes EL3 RAS CBB Slave Error).
// Use FE_SW (0x30000, NVC373_DISP_CAPABILITIES) and official CPU-RM apertures
// verified in nv-kernel-display-driver (kern_disp_0300.c / disp_capabilities.c).
// ---------------------------------------------------------------------------
static constexpr uint32_t kRegFeSwSysCap          = pdispOff(0x00640000U); // 0x30000 (NVC373_SYS_CAP)
static constexpr uint32_t kRegFeSwSysCapB         = pdispOff(0x00640004U); // 0x30004 (NVC373_SYS_CAPB)
static constexpr uint32_t kRegSfUser0Base         = pdispOff(0x006F0000U); // 0xE0000 (NVC371_DISP_SF_USER)

// Head Timing Event / Interrupt Registers (ga102/dev_display_withoffset.ref.txt)
static constexpr inline uint32_t regFeEvtStatHeadTiming(uint32_t h)  { return pdispOff(0x00611800U + h * 4U); } // 0x1800
static constexpr inline uint32_t regFeEvtEnClrHeadTiming(uint32_t h) { return pdispOff(0x00611900U + h * 4U); } // 0x1900
static constexpr inline uint32_t regFeEvtEnSetHeadTiming(uint32_t h) { return pdispOff(0x00611980U + h * 4U); } // 0x1980
static constexpr uint32_t kRegFeEvtDispatch                          = pdispOff(0x00611A00U);                     // 0x1A00

static constexpr inline uint32_t regFeRmIntrStatHeadTiming(uint32_t h){ return pdispOff(0x00611C00U + h * 4U); } // 0x1C00
static constexpr uint32_t kRegFeRmIntrStatCtrlDisp                    = pdispOff(0x00611C30U);                     // 0x1C30
static constexpr inline uint32_t regFeRmIntrMskHeadTiming(uint32_t h) { return pdispOff(0x00611CC0U + h * 4U); } // 0x1CC0
static constexpr inline uint32_t regFePmuIntrMskHeadTiming(uint32_t h){ return pdispOff(0x00611D00U + h * 4U); } // 0x1D00
static constexpr inline uint32_t regFeGspIntrMskHeadTiming(uint32_t h){ return pdispOff(0x00611D40U + h * 4U); } // 0x1D40
static constexpr inline uint32_t regFeRmIntrEnHeadTiming(uint32_t h)  { return pdispOff(0x00611D80U + h * 4U); } // 0x1D80
static constexpr uint32_t kRegFeRmIntrDispatch                        = pdispOff(0x00611EC0U);                     // 0x1EC0

// Head timing event bit positions
static constexpr uint32_t kHeadEvtLoadV           = 1U << 0;
static constexpr uint32_t kHeadEvtLastData        = 1U << 1;
static constexpr uint32_t kHeadEvtVblank          = 1U << 2;
static constexpr uint32_t kHeadEvtVactiveVblank   = 1U << 3;
static constexpr uint32_t kHeadEvtRgStall         = 1U << 4;
static constexpr uint32_t kHeadEvtRgLineA         = 1U << 5;
static constexpr uint32_t kHeadEvtRgLineB         = 1U << 6;

// Postcomp & Raster Generator (RG) per-head registers (stride 0x800 = 2048)
static constexpr inline uint32_t regPostcompLoadVCounter(uint32_t h) { return pdispOff(0x0061611CU + h * 0x800U); } // 0x611C
static constexpr inline uint32_t regRgStatus(uint32_t h)             { return pdispOff(0x00616314U + h * 0x800U); } // 0x6314
static constexpr inline uint32_t regRgInLoadVCounter(uint32_t h)     { return pdispOff(0x00616320U + h * 0x800U); } // 0x6320
static constexpr inline uint32_t regRgDpca(uint32_t h)               { return pdispOff(0x00616330U + h * 0x800U); } // 0x6330
static constexpr inline uint32_t regRgDpcb(uint32_t h)               { return pdispOff(0x00616334U + h * 0x800U); } // 0x6334
static constexpr inline uint32_t regRgLineAIntr(uint32_t h)          { return pdispOff(0x00616348U + h * 0x800U); } // 0x6348
static constexpr inline uint32_t regRgLineBIntr(uint32_t h)          { return pdispOff(0x0061634CU + h * 0x800U); } // 0x634C

// NV_PDISP_RG_STATUS fields
static constexpr uint32_t kRgStatusOpmodeShift    = 14U;
static constexpr uint32_t kRgStatusOpmodeMask     = 0x3U;
static constexpr uint32_t kRgStatusOpmodeSleep    = 0U;
static constexpr uint32_t kRgStatusOpmodeSnooze   = 1U;
static constexpr uint32_t kRgStatusOpmodeAwake    = 2U;
static constexpr uint32_t kRgStatusVsyncBit       = 1U << 20;
static constexpr uint32_t kRgStatusVblnkBit       = 1U << 21;
static constexpr uint32_t kRgStatusLockedBit      = 1U << 30;

// NV_PDISP_RG_LINE_{A,B}_INTR fields
static constexpr uint32_t kRgLineIntrEnableBit    = 1U << 31;
static constexpr uint32_t kRgLineIntrLineMask     = 0xFFFFU;

// UDISP Channel User Areas (relative to 0x13800000)
static constexpr uint32_t kUdispCoreAssy          = pdispOff(0x00680000U); // 0x70000
static constexpr uint32_t kUdispCoreArmed         = pdispOff(0x00688000U); // 0x78000
static constexpr inline uint32_t udispWinAssy(uint32_t w)  { return pdispOff(0x00690000U + w * 0x1000U); } // 0x80000
static constexpr inline uint32_t udispWinArmed(uint32_t w) { return pdispOff(0x00690800U + w * 0x1000U); } // 0x80800
static constexpr inline uint32_t udispCursAssy(uint32_t h) { return pdispOff(0x006D8000U + h * 0x1000U); } // 0xC8000
static constexpr inline uint32_t udispCursArmed(uint32_t h){ return pdispOff(0x006D8800U + h * 0x1000U); } // 0xC8800

// NVC67E Window Channel Method Offsets (open-gpu-doc/classes/display/clc67e.h)
static constexpr uint32_t kWinMethPut             = 0x000U;
static constexpr uint32_t kWinMethGet             = 0x004U;
static constexpr uint32_t kWinMethUpdate          = 0x200U;
static constexpr uint32_t kWinMethSetSize         = 0x224U;
static constexpr uint32_t kWinMethSetStorage      = 0x228U;
static constexpr uint32_t kWinMethSetParams       = 0x22CU;
static constexpr uint32_t kWinMethSetPlanarStor0  = 0x230U;
static constexpr uint32_t kWinMethSetCtxDmaIso0   = 0x240U;
static constexpr uint32_t kWinMethSetOffset0      = 0x260U;
static constexpr uint32_t kWinMethSetPointIn0     = 0x290U;
static constexpr uint32_t kWinMethSetSizeIn       = 0x298U;
static constexpr uint32_t kWinMethSetSizeOut      = 0x2A4U;
static constexpr uint32_t kWinMethSetPresentCtrl  = 0x308U;

// NVC67E_SET_PARAMS_FORMAT values
static constexpr uint32_t kWinFmtA8R8G8B8         = 0xCFU;
static constexpr uint32_t kWinFmtX8R8G8B8         = 0xE6U;
static constexpr uint32_t kWinFmtA8B8G8R8         = 0xD5U;
static constexpr uint32_t kWinFmtX8B8G8R8         = 0xF9U;

// NVC67A Cursor Immediate PIO Method Offsets (open-gpu-doc/classes/display/clc67a.h)
static constexpr uint32_t kCursMethFree           = 0x008U;
static constexpr uint32_t kCursMethUpdate         = 0x200U;
static constexpr uint32_t kCursMethInterlockFlags = 0x204U;
static constexpr uint32_t kCursMethHotSpotOut0    = 0x208U;
static constexpr uint32_t kCursUpdateReleaseElv   = 1U << 0;

// ---------------------------------------------------------------------------
// ARM SMMU-500 Global Register Offsets (for smmu_iso@10000000 & smmu_niso0@12000000)
// ---------------------------------------------------------------------------
static constexpr uint32_t kSmmuScr0               = 0x0000U;
static constexpr uint32_t kSmmuSacr               = 0x0010U;
static constexpr uint32_t kSmmuIdr0               = 0x0020U;
static constexpr uint32_t kSmmuIdr1               = 0x0024U;
static constexpr uint32_t kSmmuIdr2               = 0x0028U;
static constexpr uint32_t kSmmuGfsr               = 0x0048U;
static constexpr uint32_t kSmmuGfsynr0            = 0x0050U;
static constexpr uint32_t kSmmuGfsynr1            = 0x0054U;
static constexpr uint32_t kSmmuTlbiallnsnh        = 0x0060U;
static constexpr uint32_t kSmmuTlbgsync           = 0x0070U;
static constexpr uint32_t kSmmuTlbgstatus         = 0x0074U;
static constexpr uint32_t kSmmuSmrBase            = 0x0800U;
static constexpr uint32_t kSmmuS2crBase           = 0x0C00U;

static constexpr uint64_t kMcSidBase              = 0x02C00000ULL;
static constexpr uint32_t kMcSidNvdisplayrOff     = 0x490U;
static constexpr uint32_t kMcSidNvdisplayr1Off    = 0x508U;

static constexpr uint32_t kSmmuScr0ClientPd       = 1U << 0;
static constexpr uint32_t kSmmuScr0ExidEnable     = 1U << 3;
static constexpr uint32_t kSmmuScr0Usfcfg         = 1U << 10; // 0 = bypass unmatched streams
// Exact L4T Tegra234 smmu_iso sCR0 (0x00201C06: SMCFCFG|PTM|VMIDPNE|USFCFG|GFIE|GFRE) minus USFCFG.
static constexpr uint32_t kSmmuScr0L4tNoUsf       = 0x00201806U;
static constexpr uint32_t kSmmuIdr0Exids          = 1U << 8;
static constexpr uint32_t kSmmuIdr0S1ts           = 1U << 30;
static constexpr uint32_t kSmmuIdr0NumSmrgMask    = 0xFFU;
static constexpr uint32_t kSmmuIdr1NumCbMask      = 0xFFU;
static constexpr uint32_t kSmmuIdr1NumS2cbShift   = 16U;
static constexpr uint32_t kSmmuIdr1NumS2cbMask    = 0xFFU;
static constexpr uint32_t kSmmuIdr1NumPageNdxShift = 28U;
static constexpr uint32_t kSmmuIdr1PageSize64k    = 1U << 31;
static constexpr uint32_t kSmmuIdr2Ptfsv8_4k      = 1U << 12;
static constexpr uint32_t kSmmuSmrValid           = 1U << 31;
static constexpr uint32_t kSmmuS2crExidValid      = 1U << 11;
static constexpr uint32_t kSmmuS2crCbIdxMask      = 0xFFU;
static constexpr uint32_t kSmmuS2crTypeShift      = 16U;
static constexpr uint32_t kSmmuS2crTypeMask       = 0x3U;
static constexpr uint32_t kSmmuS2crTypeTrans      = 0U;
static constexpr uint32_t kSmmuS2crTypeBypass     = 1U;
static constexpr uint32_t kSmmuS2crTypeFault      = 2U;

// SMMU-500 GR1 / Context Bank offsets (verified against ArmSmmu4KProgram.c / ArmSmmu4KContext.c)
static constexpr uint32_t kSmmuGr1Cba2rOff        = 0x0800U;
static constexpr uint32_t kSmmuCbSctlr            = 0x000U;
static constexpr uint32_t kSmmuCbActlr            = 0x004U;
static constexpr uint32_t kSmmuCbTcr2             = 0x010U;
static constexpr uint32_t kSmmuCbTtbr0            = 0x020U;
static constexpr uint32_t kSmmuCbTtbr1            = 0x028U;
static constexpr uint32_t kSmmuCbTcr              = 0x030U;
static constexpr uint32_t kSmmuCbMair0            = 0x038U;
static constexpr uint32_t kSmmuCbMair1            = 0x03CU;
static constexpr uint32_t kSmmuCbFsr              = 0x058U;
static constexpr uint32_t kSmmuCbFar              = 0x060U;
static constexpr uint32_t kSmmuCbTlbiasid         = 0x610U;
static constexpr uint32_t kSmmuCbTlbiall          = 0x618U;
static constexpr uint32_t kSmmuCbTlbsync          = 0x7F0U;
static constexpr uint32_t kSmmuCbTlbstatus        = 0x7F4U;
static constexpr uint32_t kSmmuCbFsrFaultMask     = 0xC00001FEU;
static constexpr uint32_t kSmmuCbarS1S2Bypass     = 0x1F300U; // Stage-1 translation, Stage-2 bypass
static constexpr uint32_t kSmmuCba2rVa64          = 0x1U;
static constexpr uint32_t kSmmuCbSctlrEnable      = 0x00000167U; // L4T 0x67 (M|TRE|AFE|CFRE|CFIE) + HUPCF
static constexpr uint32_t kSmmuCbActlrL4t         = 0x00000001U; // CPRE=1 (matches L4T CB[2] ACTLR=0x1)
static constexpr uint32_t kSmmuCbMair0NcWb        = 0xF404FF44U; // Matches L4T CB[2] MAIR0 (Attr0=0x44 NC, Attr1=0xFF WB)
// 39-bit VA (T0SZ=25, 3-level 4K), TG0=4K, TG1=4K, EPD1=1, non-coherent walk (0x2000).
static constexpr uint32_t kSmmuCbTcr39Bit4k       = (2U << 30) | (1U << 23) | 0x2000U | (64U - 39U);
// 48-bit VA (T0SZ=16, 4-level 4K), EPD1=1, SH0=2 (exact L4T CB[2] TCR=0x00802010).
static constexpr uint32_t kSmmuCbTcr48Bit4k       = 0x00802010U;
// PASize=5 (48-bit OAS), AS=1 (16-bit ASID), TBI0/1=1, SEP=7 (exact L4T CB[2] TCR2=0x00038075).
static constexpr uint32_t kSmmuCbTcr2Oa40         = 0x00038075U;
// Tegra234 SMMU-500 stream IDs carry upper bits [14:7]; L4T programs SMR.MASK=0x7F80 (smr=0xFF800001 for SID 0x1).
static constexpr uint32_t kSmmuSmrTegra234Mask    = (0x7F80U << 16);

// ---------------------------------------------------------------------------
// Generic MMIO Callback Table (enables deterministic Linux host unit tests)
// ---------------------------------------------------------------------------
struct MmioOps {
    void *ctx;
    uint32_t (*read32)(void *ctx, uint32_t off);
    void (*write32)(void *ctx, uint32_t off, uint32_t val);
    void (*barrier)(void *ctx);
    void (*delayUs)(void *ctx, uint32_t us);
};

// ---------------------------------------------------------------------------
// RG_DPCA Helpers
// ---------------------------------------------------------------------------
static inline uint16_t dpcaLineCnt(uint32_t dpca) {
    return static_cast<uint16_t>(dpca & 0xFFFFU);
}

static inline uint16_t dpcaFrmCnt(uint32_t dpca) {
    return static_cast<uint16_t>((dpca >> 16) & 0xFFFFU);
}

static inline uint32_t rgStatusOpmode(uint32_t status) {
    return (status >> kRgStatusOpmodeShift) & kRgStatusOpmodeMask;
}

// ---------------------------------------------------------------------------
// Stage 1 Firewall-Safe Read-Only Diagnostic Snapshot (Official T234D CCPLEX Apertures)
// Proven by nv-kernel-display-driver (kdispGetBaseOffset_v04_02 callers):
//   ONLY 0x13830000 (FE_SW), 0x13870000..0x138DFFFF (UDISP), and 0x138E0000 (SF_USER)
//   are ever mapped/accessed by CCPLEX on Tegra234; 0x13800000..0x1382FFFF is DCE-owned.
// ---------------------------------------------------------------------------
struct HeadSnapshot {
    bool exists;
    bool moving;
    uint32_t dpca0;
    uint32_t dpca1;
    uint32_t loadvCounter;
    uint32_t rmIntrStat;
};

struct DisplayProbeSnapshot {
    bool valid;
    int32_t activeHead; // -1 if none
    uint32_t swSysCap;  // NVC373_SYS_CAP (0x30000)
    uint32_t swSysCapB; // NVC373_SYS_CAPB (0x30004)
    uint32_t coreArmed0;// UDISP Core ARMED +0x000 (0x78000)
    uint32_t win0Put;   // UDISP Win0 PUT (0x80000)
    uint32_t win0Get;   // UDISP Win0 GET (0x80004)
    uint32_t win0ArmedSize;   // UDISP Win0 ARMED SET_SIZE (0x80A24)
    uint32_t win0ArmedParams; // UDISP Win0 ARMED SET_PARAMS (0x80A2C)
    uint32_t win0ArmedPlanar; // UDISP Win0 ARMED SET_PLANAR_STORAGE(0) (0x80A30)
    uint32_t win0ArmedCtxDma; // UDISP Win0 ARMED SET_CTX_DMA_ISO(0) (0x80A40)
    uint32_t win0ArmedOffset; // UDISP Win0 ARMED SET_OFFSET(0) (0x80A60)
    uint32_t curs0Free; // UDISP Curs0 FREE (0xC8008)
    uint32_t sfUser0;   // NV_PDISP_SF_USER_0 (0xE0000)
    uint32_t rmIntrDispatch;
    uint32_t evtDispatch;
    HeadSnapshot heads[kMaxHeads];
};

// Probe mask bits for incremental firewall-safe bringup:
// Default kProbeAllSafe NEVER touches 0x13800000..0x1382FFFF!
static constexpr uint32_t kProbeSmmuDce   = 1U << 0; // SMMU_ISO + SMMU_NISO0 + DCE HSP (outside 0x13800000)
static constexpr uint32_t kProbeFeSwCaps  = 1U << 1; // FE_SW NVC373_SYS_CAP/B (0x30000/0x30004)
static constexpr uint32_t kProbeUdispUser = 1U << 2; // UDISP Core/Win0/Curs0 + SF_USER (0x78000/0x80000/0xC8008/0xE0000)
static constexpr uint32_t kProbeRgDpca    = 1U << 4; // Explicit opt-in ONLY: RG_DPCA/LOADV (0x6330/0x611C)
static constexpr uint32_t kProbeRmIntr    = 1U << 5; // Explicit opt-in ONLY: FE_RM_INTR (0x1EC0/0x1C00)
static constexpr uint32_t kProbeAllSafe   = kProbeSmmuDce | kProbeFeSwCaps | kProbeUdispUser;

static inline DisplayProbeSnapshot probeNvdisplayReadOnly(const MmioOps &io,
                                                          uint32_t probeMask = kProbeAllSafe) {
    DisplayProbeSnapshot snap = {};
    snap.activeHead = -1;
    if (!io.read32) return snap;

    if ((probeMask & kProbeFeSwCaps) != 0U) {
        snap.swSysCap  = io.read32(io.ctx, kRegFeSwSysCap);
        snap.swSysCapB = io.read32(io.ctx, kRegFeSwSysCapB);
        if (snap.swSysCap == 0xFFFFFFFFU && snap.swSysCapB == 0xFFFFFFFFU) {
            return snap;
        }
    }
    snap.valid = true;

    if ((probeMask & kProbeUdispUser) != 0U) {
        snap.coreArmed0      = io.read32(io.ctx, kUdispCoreArmed);
        snap.win0Put         = io.read32(io.ctx, udispWinAssy(0U) + kWinMethPut);
        snap.win0Get         = io.read32(io.ctx, udispWinAssy(0U) + kWinMethGet);
        snap.win0ArmedSize   = io.read32(io.ctx, udispWinArmed(0U) + kWinMethSetSize);
        snap.win0ArmedParams = io.read32(io.ctx, udispWinArmed(0U) + kWinMethSetParams);
        snap.win0ArmedPlanar = io.read32(io.ctx, udispWinArmed(0U) + kWinMethSetPlanarStor0);
        snap.win0ArmedCtxDma = io.read32(io.ctx, udispWinArmed(0U) + kWinMethSetCtxDmaIso0);
        snap.win0ArmedOffset = io.read32(io.ctx, udispWinArmed(0U) + kWinMethSetOffset0);
        snap.curs0Free       = io.read32(io.ctx, udispCursAssy(0U) + kCursMethFree);
        snap.sfUser0         = io.read32(io.ctx, kRegSfUser0Base);
    }

    if ((probeMask & kProbeRmIntr) != 0U) {
        snap.rmIntrDispatch = io.read32(io.ctx, kRegFeRmIntrDispatch);
        snap.evtDispatch    = io.read32(io.ctx, kRegFeEvtDispatch);
    }

    // Determine which heads to inspect: use FE_SW cap bits when non-zero, else head 0..1 on Orin.
    const uint32_t headMask = ((probeMask & kProbeFeSwCaps) != 0U && (snap.swSysCap & 0xFU) != 0U)
        ? (snap.swSysCap & 0xFU) : 0x3U;

    if ((probeMask & kProbeRgDpca) != 0U) {
        for (uint32_t h = 0U; h < kMaxHeads; ++h) {
            HeadSnapshot &hs = snap.heads[h];
            hs.exists = ((headMask >> h) & 1U) != 0U;
            if (!hs.exists) continue;
            hs.dpca0        = io.read32(io.ctx, regRgDpca(h));
            hs.loadvCounter = io.read32(io.ctx, regPostcompLoadVCounter(h));
            if ((probeMask & kProbeRmIntr) != 0U) {
                hs.rmIntrStat = io.read32(io.ctx, regFeRmIntrStatHeadTiming(h));
            }
        }
        if (io.delayUs) io.delayUs(io.ctx, 120U); // ~8 scanlines at 1080p60
        for (uint32_t h = 0U; h < kMaxHeads; ++h) {
            HeadSnapshot &hs = snap.heads[h];
            if (!hs.exists) continue;
            hs.dpca1  = io.read32(io.ctx, regRgDpca(h));
            hs.moving = (hs.dpca1 != hs.dpca0 && hs.dpca0 != 0xFFFFFFFFU && hs.dpca1 != 0xFFFFFFFFU);
            if (hs.moving && snap.activeHead < 0) {
                snap.activeHead = static_cast<int32_t>(h);
            }
        }
    }

    return snap;
}

// ---------------------------------------------------------------------------
// DCE-Safe Head Timing Interrupt Event Selection & Arm/Disarm/ISR Controller
// ---------------------------------------------------------------------------
enum class VblankEventChoice : uint32_t {
    Auto     = 0U, // Prefer VBLANK if not GSP-masked, else LAST_DATA, else RG_LINE_B
    Vblank   = 1U, // Force VBLANK (bit 2)
    LastData = 2U, // Force LAST_DATA (bit 1)
    RgLineB  = 3U, // Force RG_LINE_B (bit 6, programmed at vactive line)
};

static inline uint32_t selectSafeVblankEventBit(uint32_t gspIntrMsk, VblankEventChoice pref) {
    if (pref == VblankEventChoice::Vblank)   return kHeadEvtVblank;
    if (pref == VblankEventChoice::LastData) return kHeadEvtLastData;
    if (pref == VblankEventChoice::RgLineB)  return kHeadEvtRgLineB;
    if ((gspIntrMsk & kHeadEvtVblank) == 0U)   return kHeadEvtVblank;
    if ((gspIntrMsk & kHeadEvtLastData) == 0U) return kHeadEvtLastData;
    return kHeadEvtRgLineB;
}

struct VblankController {
    MmioOps io = {};
    uint32_t head = 0U;
    uint32_t eventBit = kHeadEvtVblank;
    uint32_t rgLineTarget = 1080U;
    bool initialized = false;
    bool armed = false;
    bool savedRegs = false;

    uint32_t origRmIntrMsk = 0U;
    uint32_t origRmIntrEn = 0U;
    uint32_t origRgLineBIntr = 0U;

    volatile uint64_t lastVblankAbs = 0ULL;
    volatile uint64_t irqCount = 0ULL;
    volatile uint64_t spuriousCount = 0ULL;
    volatile uint32_t lastDpca = 0U;

    bool init(const MmioOps &ops, uint32_t activeHead, uint32_t vactiveLine,
              VblankEventChoice pref = VblankEventChoice::Auto) {
        if (!ops.read32 || !ops.write32 || activeHead >= kMaxHeads) return false;
        io = ops;
        head = activeHead;
        rgLineTarget = vactiveLine ? vactiveLine : 1080U;
        const uint32_t gspMask = io.read32(io.ctx, regFeGspIntrMskHeadTiming(head));
        eventBit = selectSafeVblankEventBit(gspMask, pref);
        savedRegs = false;
        armed = false;
        initialized = true;
        return true;
    }

    void arm(bool enable) {
        if (!initialized) return;
        if (enable) {
            if (!savedRegs) {
                origRmIntrMsk   = io.read32(io.ctx, regFeRmIntrMskHeadTiming(head));
                origRmIntrEn    = io.read32(io.ctx, regFeRmIntrEnHeadTiming(head));
                origRgLineBIntr = io.read32(io.ctx, regRgLineBIntr(head));
                savedRegs = true;
            }
            if (eventBit == kHeadEvtRgLineB) {
                const uint32_t val = kRgLineIntrEnableBit | (rgLineTarget & kRgLineIntrLineMask);
                io.write32(io.ctx, regRgLineBIntr(head), val);
            }
            // Clear any stale pending latch for our event bit only.
            io.write32(io.ctx, regFeEvtStatHeadTiming(head), eventBit);
            // Enable event generation, route to RM tree (never touch GSP mask!), and unmask RM IRQ.
            io.write32(io.ctx, regFeEvtEnSetHeadTiming(head), eventBit);
            const uint32_t msk = io.read32(io.ctx, regFeRmIntrMskHeadTiming(head));
            io.write32(io.ctx, regFeRmIntrMskHeadTiming(head), msk | eventBit);
            const uint32_t en = io.read32(io.ctx, regFeRmIntrEnHeadTiming(head));
            io.write32(io.ctx, regFeRmIntrEnHeadTiming(head), en | eventBit);
            if (io.barrier) io.barrier(io.ctx);
            armed = true;
        } else {
            const uint32_t en = io.read32(io.ctx, regFeRmIntrEnHeadTiming(head));
            io.write32(io.ctx, regFeRmIntrEnHeadTiming(head), en & ~eventBit);
            if (savedRegs) {
                if (eventBit == kHeadEvtRgLineB) {
                    io.write32(io.ctx, regRgLineBIntr(head), origRgLineBIntr);
                }
                io.write32(io.ctx, regFeRmIntrMskHeadTiming(head), origRmIntrMsk);
            }
            if (io.barrier) io.barrier(io.ctx);
            armed = false;
        }
    }

    // Returns true if our head's selected VBlank event fired and was acknowledged.
    bool handleIrq(uint64_t nowAbs) {
        if (!initialized) return false;
        const uint32_t dispatch = io.read32(io.ctx, kRegFeRmIntrDispatch);
        if (((dispatch >> head) & 1U) == 0U) {
            spuriousCount = spuriousCount + 1ULL;
            return false;
        }
        const uint32_t stat = io.read32(io.ctx, regFeRmIntrStatHeadTiming(head));
        if ((stat & eventBit) == 0U) {
            spuriousCount = spuriousCount + 1ULL;
            return false;
        }
        // W1C acknowledge strictly our own event bit so any other events stay intact.
        io.write32(io.ctx, regFeEvtStatHeadTiming(head), eventBit);
        if (io.barrier) io.barrier(io.ctx);

        lastVblankAbs = nowAbs;
        lastDpca = io.read32(io.ctx, regRgDpca(head));
        irqCount = irqCount + 1ULL;
        return true;
    }
};

// ---------------------------------------------------------------------------
// Stage 1b Fallback: Hardware RG_DPCA Scanline-Locked Phase Tracker
// ---------------------------------------------------------------------------
// Uses read-only NV_PDISP_RG_DPCA (LINE_CNT + FRM_CNT) to phase-lock a software
// wake timer to exact hardware VBlank with 0 ppm long-term drift if GIC SPI 416
// is masked by DCE/LIC.
struct RgDpcaPhaseTracker {
    uint32_t vTotal = 1125U;       // Observed max(LINE_CNT)+1 (1125 for CEA 1080p60)
    uint32_t nominalPeriodUs = 16667U;
    uint16_t lastFrmCnt = 0U;
    uint16_t lastLineCnt = 0U;
    uint64_t lastWrapUs = 0ULL;
    uint32_t measuredPeriodUs = 0U;
    bool hasSample = false;

    void reset(uint32_t activeHeight, uint32_t hz) {
        vTotal = (activeHeight >= 100U && activeHeight <= 8192U) ? (activeHeight + 45U) : 1125U;
        nominalPeriodUs = (hz >= 24U && hz <= 240U) ? (1000000U / hz) : 16667U;
        lastFrmCnt = 0U;
        lastLineCnt = 0U;
        lastWrapUs = 0ULL;
        measuredPeriodUs = 0U;
        hasSample = false;
    }

    // Feed a new (dpca, nowUs) observation. Returns true if FRM_CNT advanced
    // (indicating a hardware VBlank occurred since the previous observation).
    bool observe(uint32_t dpca, uint64_t nowUs) {
        const uint16_t line = dpcaLineCnt(dpca);
        const uint16_t frm  = dpcaFrmCnt(dpca);
        if (static_cast<uint32_t>(line) + 1U > vTotal && line < 16384U) {
            vTotal = static_cast<uint32_t>(line) + 1U;
        }
        if (!hasSample) {
            hasSample = true;
            lastFrmCnt = frm;
            lastLineCnt = line;
            return false;
        }
        const uint16_t deltaFrm = static_cast<uint16_t>(frm - lastFrmCnt);
        lastFrmCnt = frm;
        lastLineCnt = line;
        if (deltaFrm == 0U) return false;

        if (deltaFrm == 1U && lastWrapUs != 0ULL && nowUs > lastWrapUs) {
            const uint64_t dt = nowUs - lastWrapUs;
            if (dt >= 3500ULL && dt <= 50000ULL) {
                measuredPeriodUs = measuredPeriodUs
                    ? static_cast<uint32_t>((static_cast<uint64_t>(measuredPeriodUs) * 3ULL + dt) / 4ULL)
                    : static_cast<uint32_t>(dt);
            }
        }
        lastWrapUs = nowUs;
        return true;
    }

    // Estimate microseconds until next FRM_CNT wrap (clamped to [250us, periodUs]).
    uint32_t estimateNextVblankUs(uint32_t dpca) const {
        const uint32_t period = measuredPeriodUs ? measuredPeriodUs : nominalPeriodUs;
        const uint32_t line = dpcaLineCnt(dpca);
        const uint32_t total = (line + 1U > vTotal) ? (line + 1U) : vTotal;
        if (total == 0U) return period;
        const uint32_t remLines = (line < total) ? (total - line) : 1U;
        uint32_t delay = static_cast<uint32_t>((static_cast<uint64_t>(remLines) * period) / total);
        if (delay < 250U) delay = 250U;
        if (delay > period) delay = period;
        return delay;
    }
};

// ---------------------------------------------------------------------------
// Stage 2 Foundation: SMMU-500 Inspector & 4-Slot Stage-1 Page Table Builder
// ---------------------------------------------------------------------------
struct SmmuSidReport {
    bool valid;
    bool clientPdBypass;
    bool exidsActive;
    bool sidMatched;
    uint32_t idr0;
    uint32_t scr0;
    uint32_t gfsr;
    uint32_t numSmrg;
    int32_t matchedSlot;
    uint32_t matchedSmr;
    uint32_t matchedS2cr;
    uint32_t s2crType; // 0=Trans, 1=Bypass, 2=Fault
};

static inline SmmuSidReport inspectSmmu500Sid(const MmioOps &io, uint16_t streamId) {
    SmmuSidReport rep = {};
    rep.matchedSlot = -1;
    if (!io.read32) return rep;

    rep.idr0 = io.read32(io.ctx, kSmmuIdr0);
    rep.scr0 = io.read32(io.ctx, kSmmuScr0);
    rep.gfsr = io.read32(io.ctx, kSmmuGfsr);
    if (rep.idr0 == 0xFFFFFFFFU && rep.scr0 == 0xFFFFFFFFU) return rep;

    rep.valid = true;
    rep.clientPdBypass = (rep.scr0 & kSmmuScr0ClientPd) != 0U;
    rep.exidsActive = ((rep.idr0 & kSmmuIdr0Exids) != 0U) && ((rep.scr0 & kSmmuScr0ExidEnable) != 0U);
    rep.numSmrg = rep.idr0 & kSmmuIdr0NumSmrgMask;
    if (rep.numSmrg > 128U) rep.numSmrg = 128U;

    const uint32_t sidMask = rep.exidsActive ? 0xFFFFU : 0x7FFFU;
    for (uint32_t i = 0U; i < rep.numSmrg; ++i) {
        const uint32_t smr  = io.read32(io.ctx, kSmmuSmrBase + i * 4U);
        const uint32_t s2cr = io.read32(io.ctx, kSmmuS2crBase + i * 4U);
        const bool slotValid = rep.exidsActive
            ? ((s2cr & kSmmuS2crExidValid) != 0U)
            : ((smr & kSmmuSmrValid) != 0U);
        if (!slotValid) continue;
        const uint32_t id   = smr & sidMask;
        const uint32_t mask = (smr >> 16) & sidMask;
        if (((static_cast<uint32_t>(streamId) ^ id) & (~mask & sidMask)) == 0U) {
            rep.sidMatched  = true;
            rep.matchedSlot = static_cast<int32_t>(i);
            rep.matchedSmr  = smr;
            rep.matchedS2cr = s2cr;
            rep.s2crType    = (s2cr >> kSmmuS2crTypeShift) & kSmmuS2crTypeMask;
            break;
        }
    }
    return rep;
}

// ARMv8-A Stage-1 4 KiB granule leaf PTE for non-coherent NVDisplay ISO DMA.
// AttrIndx=0 (Normal-NC in MAIR0=0x44), AP[2:1]=11 (EL1+EL0 RO, matching Linux
// io-pgtable-arm ARM_LPAE_PTE_AP_UNPRIV|ARM_LPAE_PTE_AP_RDONLY for unprivileged DMA),
// SH=00 (Non-shareable), AF=1, type=Block(1)/Page(3).
static constexpr uint64_t kSmmuIsoPteTable = 3ULL; // Valid L1/L2 Table Descriptor
static constexpr uint64_t kSmmuIsoBlockRoNc =
    (1ULL << 10) | // AF
    (3ULL << 6)  | // AP[2:1] = EL1+EL0 Read-Only
    (0ULL << 2)  | // AttrIndx = 0 (Normal-NC)
    1ULL;          // Valid L2 2 MiB Block Descriptor

static constexpr uint64_t kSmmuIsoPtePageRoNc =
    (1ULL << 10) | // AF
    (3ULL << 6)  | // AP[2:1] = EL1+EL0 Read-Only
    (0ULL << 2)  | // AttrIndx = 0 (Normal-NC)
    3ULL;          // Valid L3 Page Descriptor

static constexpr uint32_t kScanoutSlots          = 4U;
static constexpr uint32_t kScanoutSlotMaxPages   = 4096U; // 16 MiB per slot at 4 KiB pages
static constexpr uint32_t kScanoutSlotL3Tables   = kScanoutSlotMaxPages / 512U; // 8 L3 tables (32 KiB) per slot
static constexpr uint32_t kScanoutIovaBase       = 0x80000000U;
static constexpr uint32_t kScanoutIovaSlotStride = 0x01000000U; // 16 MiB stride

static inline uint32_t scanoutSlotIova(uint32_t slot) {
    return (slot < kScanoutSlots) ? (kScanoutIovaBase + slot * kScanoutIovaSlotStride) : 0U;
}

static inline uint32_t smmuPageSize(uint32_t idr1) {
    return (idr1 & kSmmuIdr1PageSize64k) ? 0x10000U : 0x1000U;
}

static inline uint32_t smmuCbOffset(uint32_t idr1, uint32_t bank) {
    const uint32_t pages = 1U << (((idr1 >> kSmmuIdr1NumPageNdxShift) & 0x7U) + 1U);
    return (pages + bank) * smmuPageSize(idr1);
}

// Build 3-level (39-bit VA, 4 KiB granule) Stage-1 skeleton for smmu_iso SID 0x01:
//   - Identity-maps [bootFbPhys, bootFbPhys + bootFbBytes) via 2 MiB L2 blocks so UEFI scanout never faults.
//   - Hooks 4 x 16 MiB scanout slots [0x80000000..0x83FFFFFF] to l3All[4 * 4096].
static inline bool buildSmmuIsoS1Tables(uint64_t *l1Table,
                                        uint64_t *l2SlotsTable,
                                        uint64_t l2SlotsPhys,
                                        uint64_t *l2BootTable,
                                        uint64_t l2BootPhys,
                                        uint64_t *l3All,
                                        uint64_t l3AllPhys,
                                        uint64_t bootFbPhys,
                                        uint64_t bootFbBytes) {
    constexpr uint64_t kMaxTegraPa = (1ULL << 40);
    constexpr uint64_t kVa39Limit  = (1ULL << 39);
    constexpr uint64_t kL1Span     = (1ULL << 30);
    constexpr uint64_t kL2Span     = (1ULL << 21);
    if (!l1Table || !l2SlotsTable || !l2BootTable || !l3All || !bootFbPhys || !bootFbBytes) {
        return false;
    }
    if ((l2SlotsPhys & 0xFFFULL) != 0ULL || (l2BootPhys & 0xFFFULL) != 0ULL || (l3AllPhys & 0xFFFULL) != 0ULL) {
        return false;
    }
    if (l2SlotsPhys >= kMaxTegraPa || l2BootPhys >= kMaxTegraPa ||
        l3AllPhys >= kMaxTegraPa || bootFbPhys >= kMaxTegraPa || bootFbBytes > kMaxTegraPa - bootFbPhys) {
        return false;
    }
    const uint64_t fbStart = bootFbPhys & ~(kL2Span - 1ULL);
    const uint64_t fbEndRaw = bootFbPhys + bootFbBytes;
    const uint64_t fbEnd = (fbEndRaw + kL2Span - 1ULL) & ~(kL2Span - 1ULL);
    if (fbEnd > kVa39Limit || fbStart >= fbEnd) {
        return false;
    }
    const uint32_t fbL1 = static_cast<uint32_t>(fbStart >> 30);
    const uint32_t fbL1End = static_cast<uint32_t>((fbEnd - 1ULL) >> 30);
    const uint32_t slotL1 = static_cast<uint32_t>(kScanoutIovaBase >> 30);
    // Keep table layout minimal: boot FB must lie inside a single 1 GiB region distinct from 0x80000000.
    if (fbL1 != fbL1End || fbL1 == slotL1 || fbL1 >= 512U) {
        return false;
    }
    for (uint32_t i = 0U; i < 512U; ++i) {
        l1Table[i] = 0ULL;
        l2SlotsTable[i] = 0ULL;
        l2BootTable[i] = 0ULL;
    }
    for (uint32_t i = 0U; i < kScanoutSlots * kScanoutSlotMaxPages; ++i) {
        l3All[i] = 0ULL;
    }
    // Identity-map UEFI boot framebuffer via 2 MiB Normal-NC RO blocks.
    for (uint64_t pa = fbStart; pa < fbEnd; pa += kL2Span) {
        const uint32_t l2Idx = static_cast<uint32_t>((pa & (kL1Span - 1ULL)) >> 21);
        l2BootTable[l2Idx] = (pa & 0x0000FFFFFFE00000ULL) | kSmmuIsoBlockRoNc;
    }
    l1Table[fbL1] = (l2BootPhys & 0x0000FFFFFFFFF000ULL) | kSmmuIsoPteTable;
    // Wire 4 x 16 MiB scanout slots (32 L3 pages = 128 KiB total) at 0x80000000..0x83FFFFFF.
    for (uint32_t s = 0U; s < kScanoutSlots; ++s) {
        const uint32_t baseL2 = s * kScanoutSlotL3Tables;
        for (uint32_t b = 0U; b < kScanoutSlotL3Tables; ++b) {
            const uint64_t l3Pa = l3AllPhys + (static_cast<uint64_t>(baseL2 + b) * 4096ULL);
            l2SlotsTable[baseL2 + b] = (l3Pa & 0x0000FFFFFFFFF000ULL) | kSmmuIsoPteTable;
        }
    }
    l1Table[slotL1] = (l2SlotsPhys & 0x0000FFFFFFFFF000ULL) | kSmmuIsoPteTable;
    return true;
}

// Populate an L3 leaf page table slice for a scanout slot.
// Validates 4 KiB alignment, 40-bit Tegra234 PA range, and clears trailing leaves.
static inline uint32_t buildSmmuIsoSlotLeaves(uint32_t slot,
                                              const uint64_t *pages,
                                              uint32_t count,
                                              uint64_t *l3Table,
                                              uint32_t l3Capacity) {
    if (slot >= kScanoutSlots || !pages || !count || count > kScanoutSlotMaxPages ||
        !l3Table || l3Capacity < kScanoutSlotMaxPages) {
        return 0U;
    }
    constexpr uint64_t kMaxTegraPa = (1ULL << 40);
    for (uint32_t i = 0U; i < count; ++i) {
        const uint64_t pa = pages[i];
        if (!pa || (pa & 0xFFFULL) != 0ULL || pa >= kMaxTegraPa) {
            return 0U;
        }
    }
    for (uint32_t i = 0U; i < count; ++i) {
        l3Table[i] = (pages[i] & 0x0000FFFFFFFFF000ULL) | kSmmuIsoPtePageRoNc;
    }
    for (uint32_t i = count; i < kScanoutSlotMaxPages; ++i) {
        l3Table[i] = 0ULL;
    }
    return scanoutSlotIova(slot);
}

// ---------------------------------------------------------------------------
// Stage 2 Foundation: NVC67E Window Flip & NVC67A Cursor PIO Encoders
// ---------------------------------------------------------------------------
static inline uint32_t c67eDmaMethodHeader(uint32_t methodOffsetBytes, uint32_t wordCount) {
    // NVC67E_DMA_OPCODE_METHOD(0) | METHOD_COUNT[27:18] | METHOD_OFFSET[13:2]
    return ((wordCount & 0x3FFU) << 18) | ((methodOffsetBytes >> 2) & 0xFFFU);
}

static inline uint32_t c67eDmaJumpHeader(uint32_t jumpOffsetBytes) {
    // NVC67E_DMA_OPCODE_JUMP(1) | JUMP_OFFSET[11:2]
    return (1U << 29) | ((jumpOffsetBytes >> 2) & 0x3FFU);
}

struct WindowFlipParams {
    uint32_t ctxDmaHandle;
    uint64_t surfaceOffsetBytes; // 256-byte aligned relative to ContextDMA base
    uint32_t width;
    uint32_t height;
    uint32_t strideBytes;        // Must be multiple of 64 bytes for NVDisplay pitch
    uint32_t format;             // e.g. kWinFmtA8R8G8B8 / kWinFmtX8R8G8B8
    bool tearing;
};

// Emit a complete NVC67E window flip method packet into pushbuf[0..cap-1].
// Returns number of 32-bit words written, or 0 on validation error.
static inline uint32_t encodeC67eWindowFlip(const WindowFlipParams &p, uint32_t *out, uint32_t cap) {
    if (!out || cap < 16U || !p.width || !p.height || p.width > 16384U || p.height > 16384U ||
        !p.strideBytes || (p.strideBytes & 63U) != 0U || p.strideBytes < p.width * 4U ||
        (p.surfaceOffsetBytes & 255ULL) != 0ULL) {
        return 0U;
    }
    const uint32_t pitchBlocks = p.strideBytes >> 6; // NVC67E_SET_PLANAR_STORAGE_PITCH is in 64B units
    if (pitchBlocks == 0U || pitchBlocks > 0x1FFFU) return 0U;

    uint32_t n = 0U;
    // SET_PRESENT_CONTROL: MIN_PRESENT_INTERVAL=1 (or 0 if tearing), BEGIN_MODE=NON_TEARING/IMMEDIATE
    out[n++] = c67eDmaMethodHeader(kWinMethSetPresentCtrl, 1U);
    out[n++] = p.tearing ? (1U << 4) : 1U;
    // SET_SIZE (width | height<<16)
    out[n++] = c67eDmaMethodHeader(kWinMethSetSize, 1U);
    out[n++] = (p.width & 0xFFFFU) | ((p.height & 0xFFFFU) << 16);
    // SET_PARAMS (format)
    out[n++] = c67eDmaMethodHeader(kWinMethSetParams, 1U);
    out[n++] = (p.format & 0xFFU);
    // SET_PLANAR_STORAGE(0) (pitch in 64-byte units)
    out[n++] = c67eDmaMethodHeader(kWinMethSetPlanarStor0, 1U);
    out[n++] = pitchBlocks;
    // SET_CONTEXT_DMA_ISO(0)
    out[n++] = c67eDmaMethodHeader(kWinMethSetCtxDmaIso0, 1U);
    out[n++] = p.ctxDmaHandle;
    // SET_OFFSET(0) (256-byte shifted offset)
    out[n++] = c67eDmaMethodHeader(kWinMethSetOffset0, 1U);
    out[n++] = static_cast<uint32_t>(p.surfaceOffsetBytes >> 8);
    // UPDATE (RELEASE_ELV=FALSE, LOCK_PIN_NONE)
    out[n++] = c67eDmaMethodHeader(kWinMethUpdate, 1U);
    out[n++] = 0U;
    return n;
}

// NVC67A Cursor Immediate PIO move (matches nvkms-cursor3.c MoveCursorC3).
static inline bool moveCursorC67aPio(const MmioOps &io, uint32_t head, int16_t x, int16_t y,
                                     uint32_t maxPolls = 1000U) {
    if (!io.read32 || !io.write32 || head >= kMaxHeads) return false;
    const uint32_t base = udispCursAssy(head);
    uint32_t polls = 0U;
    while ((io.read32(io.ctx, base + kCursMethFree) & 0x3FU) < 2U) {
        if (++polls >= maxPolls) return false;
        if (io.delayUs) io.delayUs(io.ctx, 1U);
    }
    const uint32_t xy = (static_cast<uint32_t>(static_cast<uint16_t>(x))) |
                        (static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16);
    io.write32(io.ctx, base + kCursMethHotSpotOut0, xy);
    io.write32(io.ctx, base + kCursMethUpdate, 0U);
    if (io.barrier) io.barrier(io.ctx);
    return true;
}

} // namespace orin_disp
