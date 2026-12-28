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
static constexpr uint32_t kMaxHwWindows          = 8U; // NVC673_SYS_CAPB low byte window scan limit
// Jetson AGX Orin 64G 256-bit LPDDR5: 16 DRAM channels x 16 bits/channel (nvimpshared.h:81).
static constexpr uint32_t kTegra234OrinDramChannels = 16U;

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
// FE_SW (NVC673_DISP_CAPABILITIES) Register Offsets (rel 0x13800000)
static constexpr uint32_t kRegFeSwSysCap          = pdispOff(0x00640000U); // 0x30000 (NVC673_SYS_CAP)
static constexpr uint32_t kRegFeSwSysCapB         = pdispOff(0x00640004U); // 0x30004 (NVC673_SYS_CAPB)
static constexpr uint32_t kRegFeSwIhubCommonCapA  = pdispOff(0x00640010U); // 0x30010 (NVC673_IHUB_COMMON_CAPA)
static constexpr uint32_t kRegFeSwIhubCommonCapC  = pdispOff(0x00640018U); // 0x30018 (NVC673_IHUB_COMMON_CAPC)
static constexpr inline uint32_t regFeSwPostcompHeadHdrCapA(uint32_t h) {
    return pdispOff(0x00640680U + h * 32U); // 0x30680 + h*32
}
static constexpr inline uint32_t regFeSwPostcompHeadHdrCapB(uint32_t h) {
    return pdispOff(0x00640684U + h * 32U); // 0x30684 + h*32
}
static constexpr inline uint32_t regFeSwPostcompHeadHdrCapC(uint32_t h) {
    return pdispOff(0x00640688U + h * 32U); // 0x30688 + h*32
}
static constexpr inline uint32_t regFeSwPrecompWinPipeHdrCapA(uint32_t w) {
    return pdispOff(0x00640780U + w * 32U); // 0x30780 + w*32
}
static constexpr inline uint32_t regFeSwPrecompWinPipeHdrCapB(uint32_t w) {
    return pdispOff(0x00640784U + w * 32U); // 0x30784 + w*32
}

// NVC673 FE_SW capability bits (open-gpu-kernel-modules clc673.h)
static constexpr uint32_t kIhubCapCSupportSemiPlanar = 1U << 11;
static constexpr uint32_t kIhubCapCSupportHorVerFlip = 1U << 12;
static constexpr uint32_t kPostcompCapAOcsc0Present  = 1U << 16;
static constexpr uint32_t kPostcompCapAOcsc1Present  = 1U << 17;
static constexpr uint32_t kPostcompCapASclrPresent   = 1U << 18;
static constexpr uint32_t kPostcompCapBOlutSfcLoad   = 1U << 14;
static constexpr uint32_t kPostcompCapBOlutDirect    = 1U << 15;
static constexpr inline uint32_t regFeSwPrecompWinPipeHdrCapD(uint32_t w) {
    return pdispOff(0x0064078CU + w * 32U); // 0x3078C + w*32
}
static constexpr inline uint32_t regFeSwPrecompWinPipeHdrCapF(uint32_t w) {
    return pdispOff(0x00640794U + w * 32U); // 0x30794 + w*32
}
static constexpr uint32_t kRegSfUser0Base         = pdispOff(0x006F0000U); // 0xE0000 (NVC371_DISP_SF_USER)

static constexpr uint32_t kOverlayWindows         = 4U; // Phase 4: up to 4 active overlay windows (win0..win3)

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

// UDISP Channel User Areas (relative to 0x13800000; verified against disp/v04_02/dev_disp.h)
static constexpr uint32_t kUdispCoreAssy          = pdispOff(0x00680000U); // 0x70000
static constexpr uint32_t kUdispCoreArmed         = pdispOff(0x00688000U); // 0x78000
static constexpr inline uint32_t udispWinAssy(uint32_t w)    { return pdispOff(0x00690000U + w * 0x1000U); } // 0x80000
static constexpr inline uint32_t udispWinArmed(uint32_t w)   { return pdispOff(0x00690800U + w * 0x1000U); } // 0x80800
static constexpr inline uint32_t udispWinImmAssy(uint32_t w) { return pdispOff(0x006B0000U + w * 0x1000U); } // 0xA0000
static constexpr inline uint32_t udispWinImmArmed(uint32_t w){ return pdispOff(0x006B0800U + w * 0x1000U); } // 0xA0800
static constexpr inline uint32_t udispCursAssy(uint32_t h)   { return pdispOff(0x006D8000U + h * 0x1000U); } // 0xC8000
static constexpr inline uint32_t udispCursArmed(uint32_t h)  { return pdispOff(0x006D8800U + h * 0x1000U); } // 0xC8800

// NVC67B Window Immediate DMA Channel Method Offsets (open-gpu-kernel-modules clc67b.h)
static constexpr uint32_t kWinImmMethPut             = 0x000U;
static constexpr uint32_t kWinImmMethGet             = 0x004U;
static constexpr uint32_t kWinImmMethUpdate          = 0x200U;
static constexpr uint32_t kWinImmMethSetPointOut0    = 0x208U;
static constexpr uint32_t kWinImmUpdateReleaseElv    = 1U << 0;
static constexpr uint32_t kWinImmUpdateInterlockWin  = 1U << 1;

// NVC67D Core DMA Channel Method Offsets & Bitfields (open-gpu-kernel-modules clc67d.h)
static constexpr uint32_t kCoreMethPut               = 0x000U;
static constexpr uint32_t kCoreMethGet               = 0x004U;
static constexpr uint32_t kCoreMethUpdate            = 0x200U;
static constexpr uint32_t kCoreMethSetCtxDmaNotif    = 0x208U;
static constexpr uint32_t kCoreMethSetNotifControl   = 0x20CU;
static constexpr uint32_t kCoreMethSetControl        = 0x210U;
static constexpr uint32_t kCoreMethSetInterlockFlags = 0x218U;
static constexpr uint32_t kCoreMethSetWinInterlock   = 0x21CU;
static constexpr inline uint32_t coreGetRgScanLine(uint32_t h)         { return 0x0220U + h * 0x04U; }
static constexpr uint32_t kCoreNotifCtrlModeWrite    = 0U;
static constexpr uint32_t kCoreNotifCtrlModeAwaken   = 1U;
static constexpr uint32_t kCoreNotifCtrlOffShift     = 4U;
static constexpr uint32_t kCoreNotifCtrlNotifyEnable = 1U << 12; // NVC67D_SET_NOTIFIER_CONTROL_NOTIFY_ENABLE
static constexpr inline uint32_t coreSorBase(uint32_t s)               { return 0x0300U + s * 0x20U; }
static constexpr inline uint32_t coreDsiBase(uint32_t d)               { return 0x0500U + d * 0x20U; }
static constexpr inline uint32_t coreWinSetControl(uint32_t w)         { return 0x1000U + w * 0x80U; }
static constexpr inline uint32_t coreWinSetFmtBounds(uint32_t w)       { return 0x1004U + w * 0x80U; }
static constexpr inline uint32_t coreWinSetRotFmtBounds(uint32_t w)    { return 0x1008U + w * 0x80U; }
static constexpr inline uint32_t coreWinSetMaxInputScale(uint32_t w)   { return 0x100CU + w * 0x80U; }
static constexpr inline uint32_t coreWinSetUsageBounds(uint32_t w)     { return 0x1010U + w * 0x80U; }
static constexpr inline uint32_t coreHeadBase(uint32_t h)              { return 0x2000U + h * 0x400U; }

static constexpr uint32_t kCoreWinOwnerMask          = 0xFU;
static constexpr uint32_t kCoreWinOwnerNone          = 0xFU;
// RGB_PACKED4BPP(1<<2) | RGB_PACKED8BPP(1<<3) | YUV_SEMI_PLANAR420(1<<7) | EXT_YUV_SEMI_PLANAR420(1<<13)
static constexpr uint32_t kCoreWinFmtBoundsOverlay   = (1U << 2) | (1U << 3) | (1U << 7) | (1U << 13); // 0x208C
static constexpr uint32_t kCoreWinMaxScale2x         = (2048U << 16) | 2048U; // U6.10 2.0x H & V
static constexpr uint32_t kCoreWinMaxScale4x         = (4096U << 16) | 4096U; // U6.10 4.0x H & V
static constexpr uint32_t kCoreWinUsageMaxPixelsMask = 0x7FFFU;
static constexpr uint32_t kCoreWinUsageIlutAllowed   = 1U << 16;
static constexpr uint32_t kCoreWinUsageTaps2         = 1U << 20;
static constexpr uint32_t kCoreWinUsageTaps5         = 4U << 20;
static constexpr uint32_t kCoreWinUsageUpscaling     = 1U << 24;

static constexpr uint32_t kCoreHeadUsageBoundsOff    = 0x030U;
static constexpr uint32_t kCoreHeadUsageOlutAllowed  = 1U << 4;
static constexpr uint32_t kCoreHeadCtxDmaCursor0Off  = 0x088U;
static constexpr uint32_t kCoreHeadCtrlCursorOff     = 0x09CU;
static constexpr uint32_t kCoreHeadCtxDmaCrcOff      = 0x180U;
static constexpr uint32_t kCoreHeadCrcControlOff     = 0x184U;
static constexpr uint32_t kCoreHeadDesktopAlphaRed   = 0x220U;
static constexpr uint32_t kCoreHeadDesktopGreenBlue  = 0x224U;
static constexpr uint32_t kCoreHeadClampGreenOff     = 0x238U;
static constexpr uint32_t kCoreHeadClampRedBlueOff   = 0x23CU;
static constexpr uint32_t kCoreHeadOcsc0ControlOff   = 0x240U;
static constexpr uint32_t kCoreHeadOcsc0CoeffC00Off  = 0x244U;
static constexpr uint32_t kCoreHeadOlutControlOff    = 0x280U;
static constexpr uint32_t kCoreHeadOlutFpNormScale   = 0x284U;
static constexpr uint32_t kCoreHeadCtxDmaOlutOff     = 0x288U;
static constexpr uint32_t kCoreHeadOffsetOlutOff     = 0x28CU;
static constexpr uint32_t kCoreHeadOcsc1ControlOff   = 0x29CU;

// MODE_DIRECT10 (2<<2) | INTERPOLATE_DISABLE (0) | MIRROR_DISABLE (0) | SIZE=(4+1025=1029)<<8
// Used for Precomp NVC67E_SET_ILUT_CONTROL (nvkms-evo3.c:4497).
static constexpr uint32_t kLutCtrlDirect10Identity       = (2U << 2) | (1029U << 8);        // 0x00040508
// MODE_DIRECT10 (2<<2) | INTERPOLATE_ENABLE (1) | MIRROR_DISABLE (0) | SIZE=(4+1025=1029)<<8
// Used for Postcomp NVC67D_HEAD_SET_OLUT_CONTROL when OCSC0 is disabled (nvkms-evo3.c:5154):
// exact integer UNORM10 points (i/1024.0) pass through bit-for-bit without OCSC0 +1/2048 WAR,
// while fractional alpha-blended / YUV pixels interpolate linearly in 16-bit precision.
static constexpr uint32_t kLutCtrlDirect10IdentityInterp = 1U | (2U << 2) | (1029U << 8);   // 0x00040509
// MODE_SEGMENTED (0<<2) | INTERPOLATE_ENABLE (1) | MIRROR_DISABLE (0) | SIZE=(4+508=512)<<8
static constexpr uint32_t kIlutCtrlSegmentedPq512        = 1U | (512U << 8);                // 0x00020001
static constexpr uint32_t kOlutFpNormScaleDefault        = 0xFFFFFFFFU;

// Exact valid writable NVC67D per-head method sub-offsets in [0x000..0x39C] (clc67d.h).
// Excludes reserved holes and write-only indexed FIFO 0x214 (OUTPUT_SCALER_COEFF_VALUE).
static constexpr inline bool isValidNvc67dHeadSubOffset(uint32_t sub) {
    if ((sub & 3U) != 0U || sub > 0x36CU) return false;
    if (sub <= 0x034U) return true;
    if (sub >= 0x040U && sub <= 0x04CU) return true;
    if (sub == 0x058U || sub == 0x05CU) return true;
    if (sub >= 0x064U && sub <= 0x070U) return true;
    if (sub >= 0x078U && sub <= 0x080U) return true;
    if (sub >= 0x088U && sub <= 0x0A0U) return true;
    if (sub == 0x180U || sub == 0x184U || sub == 0x18CU) return true;
    if (sub >= 0x194U && sub <= 0x1A0U) return true;
    if (sub >= 0x1A8U && sub <= 0x208U) return true;
    if (sub == 0x218U) return true;
    if (sub >= 0x220U && sub <= 0x22CU) return true;
    if (sub >= 0x238U && sub <= 0x270U) return true;
    if (sub >= 0x280U && sub <= 0x28CU) return true;
    if (sub >= 0x29CU && sub <= 0x36CU) return true;
    return false;
}

// Per-head ContextDMA / semaphore / LUT fields that must be zeroed when replaying UEFI's
// CORE ARMED state into our fresh DISP_INST_MEM (prevents FE hash-miss on stale UEFI handles).
static constexpr inline bool isSanitizedZeroNvc67dHeadSubOffset(uint32_t sub) {
    if (sub >= 0x088U && sub <= 0x094U) return true; // CURSOR CTX_DMA + OFFSET
    if (sub == 0x180U || sub == 0x184U) return true; // CRC CTX_DMA + CONTROL
    if (sub >= 0x1ACU && sub <= 0x208U) return true; // RG_REL_SEMAPHORE CTX_DMA + CONTROL + VALUE
    if (sub == 0x240U) return true;                  // OCSC0CONTROL (re-enabled explicitly on activeHead)
    if (sub >= 0x280U && sub <= 0x28CU) return true; // OLUT CONTROL + NORM_SCALE + CTX_DMA + OFFSET
    return false;
}

// NVC67E Window Channel Method Offsets (open-gpu-doc/classes/display/clc67e.h)
static constexpr uint32_t kWinMethPut             = 0x000U;
static constexpr uint32_t kWinMethGet             = 0x004U;
static constexpr uint32_t kWinMethUpdate          = 0x200U;
static constexpr uint32_t kWinMethSetSize         = 0x224U;
static constexpr uint32_t kWinMethSetStorage      = 0x228U;
static constexpr uint32_t kWinMethSetParams       = 0x22CU;
static constexpr uint32_t kWinMethSetPlanarStor0  = 0x230U;
static constexpr inline uint32_t winMethSetPlanarStor(uint32_t p) { return 0x230U + p * 4U; }
static constexpr uint32_t kWinMethSetCtxDmaIso0   = 0x240U;
static constexpr inline uint32_t winMethSetCtxDmaIso(uint32_t idx){ return 0x240U + idx * 4U; }
static constexpr uint32_t kWinMethSetOffset0      = 0x260U;
static constexpr inline uint32_t winMethSetOffset(uint32_t idx)   { return 0x260U + idx * 4U; }
static constexpr uint32_t kWinMethSetPointIn0     = 0x290U;
static constexpr uint32_t kWinMethSetSizeIn       = 0x298U;
static constexpr uint32_t kWinMethSetSizeOut      = 0x2A4U;
static constexpr uint32_t kWinMethSetInputScaler  = 0x2A8U;
static constexpr uint32_t kWinMethSetScalerCoeff  = 0x2ACU;
static constexpr uint32_t kWinMethSetCompControl  = 0x2ECU;
static constexpr uint32_t kWinMethSetCompAlpha    = 0x2F0U;
static constexpr uint32_t kWinMethSetCompFactor   = 0x2F4U;
static constexpr uint32_t kWinMethSetPresentCtrl  = 0x308U;
static constexpr uint32_t kWinMethSetScanDir      = 0x33CU;
static constexpr uint32_t kWinMethSetInterlock    = 0x370U;
static constexpr uint32_t kWinMethSetWinInterlock = 0x374U;
static constexpr uint32_t kWinMethSetFmtCoeffC00  = 0x400U;
static constexpr uint32_t kWinMethSetIlutControl  = 0x440U;
static constexpr uint32_t kWinMethSetCtxDmaIlut   = 0x444U;
static constexpr uint32_t kWinMethSetOffsetIlut   = 0x448U;
static constexpr uint32_t kWinMethSetCsc00Control = 0x45CU;
static constexpr uint32_t kWinMethSetCsc00Coeff   = 0x460U;
static constexpr uint32_t kWinMethSetCsc0LutCtrl  = 0x4A0U;
static constexpr uint32_t kWinMethSetCsc0LutSeg   = 0x4A4U;
static constexpr uint32_t kWinMethSetCsc0LutEntry = 0x4A8U;
static constexpr uint32_t kWinMethSetCsc01Control = 0x4BCU;
static constexpr uint32_t kWinMethSetCsc01Coeff   = 0x4C0U;
static constexpr uint32_t kWinMethSetCtxDmaTmoLut = 0x528U;
static constexpr uint32_t kWinMethSetOffsetTmoLut = 0x52CU;
static constexpr uint32_t kWinMethSetCsc10Control = 0x53CU;
static constexpr uint32_t kWinMethSetCsc10Coeff   = 0x540U;
static constexpr uint32_t kWinMethSetCsc1LutCtrl  = 0x580U;
static constexpr uint32_t kWinMethSetCsc1LutSeg   = 0x584U;
static constexpr uint32_t kWinMethSetCsc1LutEntry = 0x588U;
static constexpr uint32_t kWinMethSetCsc11Control = 0x59CU;
static constexpr uint32_t kWinMethSetCsc11Coeff   = 0x5A0U;

// NVC67E_SET_PARAMS_FORMAT & SWAP_UV values (NVIDIA Bug 1640117)
static constexpr uint32_t kWinFmtA8R8G8B8         = 0xCFU; // 'BGRA' (LE: B,G,R,A -> [31:24]=A,[23:16]=R,[15:8]=G,[7:0]=B)
static constexpr uint32_t kWinFmtX8R8G8B8         = 0xE6U;
static constexpr uint32_t kWinFmtA8B8G8R8         = 0xD5U;
static constexpr uint32_t kWinFmtX8B8G8R8         = 0xF9U;
static constexpr uint32_t kWinFmtA2R10G10B10      = 0xDFU; // 'l10r' (LE: [31:30]=A,[29:20]=R,[19:10]=G,[9:0]=B)
static constexpr uint32_t kWinFmtA2B10G10R10      = 0xD1U;
static constexpr uint32_t kWinFmtRf16Gf16Bf16Af16 = 0xCAU; // 'RGhA' (FP16 RGBA)
static constexpr uint32_t kWinFmtY8V8U8N420       = 0x38U; // NV12 base format
static constexpr uint32_t kWinFmtY10V10U10N420    = 0x58U; // P010 base format
static constexpr uint32_t kWinParamsSwapUvEnable  = 1U << 19;
static constexpr uint32_t kWinParamsNv12          = kWinFmtY8V8U8N420 | kWinParamsSwapUvEnable;    // 0x00080038
static constexpr uint32_t kWinParamsP010          = kWinFmtY10V10U10N420 | kWinParamsSwapUvEnable; // 0x00080058

// NVC67E UPDATE / SCALER / CSC / COMPOSITION bitfields
static constexpr uint32_t kWinUpdateReleaseElv        = 1U << 0;
static constexpr uint32_t kWinUpdateInterlockWinImm   = 1U << 12;
static constexpr uint32_t kWinInterlockWithCore       = 1U << 0;
static constexpr uint32_t kWinScalerTaps2HV           = 1U | (1U << 4); // 0x11: V_TAPS_2 | H_TAPS_2
static constexpr uint32_t kWinScalerTaps5HV           = 4U | (4U << 4); // 0x44: V_TAPS_5 | H_TAPS_5
static constexpr uint32_t kWinCscLutEnableInterp      = 1U | (1U << 4); // 0x11: INTERPOLATE_ENABLE | ENABLE_ENABLE
static constexpr uint32_t kWinCompBypassEnable        = 1U << 16;
// OPAQUE: SRC_COLOR_MATCH=ONE(1) | SRC_COLOR_NOMATCH=ONE(1<<4), DST_COLOR=ZERO(0)
static constexpr uint32_t kWinCompFactorOpaque        = 0x00000011U;
// PREMULT_ALPHA with COLOR_KEY_SELECT=DISABLE (nvkms-evo3.c:4707-4768, 5230-5234):
// NVDisplay forbids alpha-blending on NO_MATCH[0] when COLOR_KEY_SELECT=DISABLE!
// MATCH[1]: SRC_COLOR_MATCH=K1(2) | DST_COLOR_MATCH=NEG_K1_TIMES_SRC(7<<8) with K1=255;
// NO_MATCH[0]: OPAQUE SRC_COLOR_NOMATCH=ONE(1<<4) | DST_COLOR_NOMATCH=ZERO(0).
static constexpr uint32_t kWinCompFactorPremultAlpha  = 0x00000712U;

static constexpr inline uint32_t eyeAndPlaneToCtxDmaIdx(uint32_t eye, uint32_t plane) {
    return (eye & 1U) + ((plane & 3U) << 1);
}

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

static constexpr uint32_t kScanoutSlots          = 12U;
static constexpr uint32_t kScanoutSlotMaxPages   = 8192U; // 32 MiB per slot at 4 KiB pages
static constexpr uint32_t kScanoutSlotL3Tables   = kScanoutSlotMaxPages / 512U; // 16 L3 tables (64 KiB) per slot
static constexpr uint32_t kScanoutTotalL3Tables  = kScanoutSlots * kScanoutSlotL3Tables; // 192 L3 pages (768 KiB)
static constexpr uint32_t kScanoutIovaBase       = 0x80000000U;
static constexpr uint32_t kScanoutIovaSlotStride = 0x02000000U; // 32 MiB stride (0x80000000..0x97FFFFFF)
static constexpr uint32_t kLutIovaL2Index        = kScanoutTotalL3Tables; // L2 index 192 -> 0x98000000
static constexpr uint32_t kLutIovaBase           = kScanoutIovaBase + kLutIovaL2Index * 0x00200000U; // 0x98000000
static constexpr uint32_t kLutTotalBytes         = 32768U; // 32 KiB shared resident LUT buffer
static constexpr uint32_t kLutPages              = kLutTotalBytes / 4096U; // 8 x 4 KiB pages
static constexpr uint32_t kLutOffIlutIdentity    = 0x0000U; // 8256 B (32B VSS + 1025 x 8B FP16)
static constexpr uint32_t kLutBytesIlutIdentity  = 32U + 1025U * 8U;
static constexpr uint32_t kLutOffIlutPqEotf      = 0x3000U; // 4096 B (4K-aligned: 32B VSS + 508 x 8B FP16)
static constexpr uint32_t kLutBytesIlutPqEotf    = 32U + 508U * 8U;
static constexpr uint32_t kLutOffOlutIdentity    = 0x4000U; // 8256 B (4K-aligned: 32B VSS + 1025 x 8B UNORM16)
static constexpr uint32_t kLutBytesOlutIdentity  = 32U + 1025U * 8U;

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
//   - Hooks 12 x 32 MiB scanout slots [0x80000000..0x97FFFFFF] to l3All[12 * 8192] (192 L3 pages).
//   - Optionally hooks L2 index 192 (0x98000000) to l3Lut mapping [lutPhys, lutPhys + lutPages*4096)
//     so NVC67E ILUT & NVC67D OLUT DMA reads over SID 0x01 resolve through smmu_iso Stage-1.
static inline bool buildSmmuIsoS1Tables(uint64_t *l1Table,
                                        uint64_t *l2SlotsTable,
                                        uint64_t l2SlotsPhys,
                                        uint64_t *l2BootTable,
                                        uint64_t l2BootPhys,
                                        uint64_t *l3All,
                                        uint64_t l3AllPhys,
                                        uint64_t bootFbPhys,
                                        uint64_t bootFbBytes,
                                        uint64_t *l3Lut = nullptr,
                                        uint64_t l3LutPhys = 0ULL,
                                        uint64_t lutPhys = 0ULL,
                                        uint32_t lutPages = 0U) {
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
    const bool mapLut = (l3Lut != nullptr || l3LutPhys != 0ULL || lutPhys != 0ULL || lutPages != 0U);
    if (mapLut) {
        if (!l3Lut || !l3LutPhys || !lutPhys || !lutPages || lutPages > 512U ||
            (l3LutPhys & 0xFFFULL) != 0ULL || (lutPhys & 0xFFFULL) != 0ULL ||
            l3LutPhys >= kMaxTegraPa || lutPhys >= kMaxTegraPa ||
            static_cast<uint64_t>(lutPages) * 4096ULL > kMaxTegraPa - lutPhys ||
            kLutIovaL2Index >= 512U) {
            return false;
        }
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
    // Wire 12 x 32 MiB scanout slots (192 L3 pages = 768 KiB total) at 0x80000000..0x97FFFFFF.
    for (uint32_t s = 0U; s < kScanoutSlots; ++s) {
        const uint32_t baseL2 = s * kScanoutSlotL3Tables;
        for (uint32_t b = 0U; b < kScanoutSlotL3Tables; ++b) {
            const uint64_t l3Pa = l3AllPhys + (static_cast<uint64_t>(baseL2 + b) * 4096ULL);
            l2SlotsTable[baseL2 + b] = (l3Pa & 0x0000FFFFFFFFF000ULL) | kSmmuIsoPteTable;
        }
    }
    if (mapLut) {
        for (uint32_t i = 0U; i < 512U; ++i) {
            l3Lut[i] = (i < lutPages)
                ? (((lutPhys + static_cast<uint64_t>(i) * 4096ULL) & 0x0000FFFFFFFFF000ULL) | kSmmuIsoPtePageRoNc)
                : 0ULL;
        }
        l2SlotsTable[kLutIovaL2Index] = (l3LutPhys & 0x0000FFFFFFFFF000ULL) | kSmmuIsoPteTable;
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

// ---------------------------------------------------------------------------
// Phase 4: Hardware Precomp Window Capabilities, Color Matrices, Scaler & LUTs
// Verified bit-for-bit against NVIDIA open-gpu-kernel-modules (nvkms-evo3.c).
// Strictly zero floating-point instructions (-mgeneral-regs-only safe).
// ---------------------------------------------------------------------------
struct PostcompHeadCaps {
    bool usable       = false;
    bool ocsc0Present = false;
    bool ocsc1Present = false;
    bool sclrPresent  = false;
    bool olutSfcLoad  = false;
    bool olutDirect   = false;
    uint32_t capA     = 0U;
    uint32_t capB     = 0U;
    uint32_t capC     = 0U;
};

static inline PostcompHeadCaps readPostcompHeadCaps(const MmioOps &io, uint32_t h, uint32_t sysCap = 0x3U) {
    PostcompHeadCaps c = {};
    const uint32_t headMask = (sysCap != 0U && sysCap != 0xFFFFFFFFU) ? (sysCap & 0xFFU) : 0x3U;
    if (h >= kMaxHeads || ((headMask >> h) & 1U) == 0U || !io.read32) return c;
    c.usable = true;
    c.capA = io.read32(io.ctx, regFeSwPostcompHeadHdrCapA(h));
    c.capB = io.read32(io.ctx, regFeSwPostcompHeadHdrCapB(h));
    c.capC = io.read32(io.ctx, regFeSwPostcompHeadHdrCapC(h));
    if (c.capA != 0U && c.capA != 0xFFFFFFFFU) {
        c.ocsc0Present = (c.capA & kPostcompCapAOcsc0Present) != 0U;
        c.ocsc1Present = (c.capA & kPostcompCapAOcsc1Present) != 0U;
        c.sclrPresent  = (c.capA & kPostcompCapASclrPresent) != 0U;
    }
    if (c.capB != 0U && c.capB != 0xFFFFFFFFU) {
        c.olutSfcLoad = (c.capB & kPostcompCapBOlutSfcLoad) != 0U;
        c.olutDirect  = (c.capB & kPostcompCapBOlutDirect) != 0U;
    }
    return c;
}

struct PrecompWinCaps {
    bool usable         = false;
    bool csc0Present    = false;
    bool csc10Present   = false;
    bool csc11Present   = false;
    bool cscLutsPresent = false;
    bool scalerPresent  = false;
    bool tmoPresent     = false;
    uint32_t maxHDownscale = 2U; // 2x or 4x
    uint32_t maxVDownscale = 2U; // 2x or 4x
    uint32_t maxPixels2Tap = 4096U;
    uint32_t maxPixels5Tap = 4096U;
};

static inline PrecompWinCaps readPrecompWinCaps(const MmioOps &io, uint32_t w, uint32_t sysCapB) {
    PrecompWinCaps c = {};
    if (w >= 32U || ((sysCapB >> w) & 1U) == 0U || !io.read32) return c;
    c.usable = true;
    const uint32_t capA = io.read32(io.ctx, regFeSwPrecompWinPipeHdrCapA(w));
    if (capA == 0U || capA == 0xFFFFFFFFU) {
        c.csc0Present = true;
        c.csc10Present = true;
        c.csc11Present = true;
        c.cscLutsPresent = true;
        c.scalerPresent = true;
        c.maxHDownscale = 4U;
        c.maxVDownscale = 4U;
        c.maxPixels2Tap = 4096U;
        c.maxPixels5Tap = 4096U;
        return c;
    }
    c.csc0Present    = ((capA & (1U << 16)) != 0U) && ((capA & (1U << 18)) != 0U);
    c.cscLutsPresent = ((capA & (1U << 17)) != 0U) && ((capA & (1U << 23)) != 0U);
    c.scalerPresent  = ((capA & (1U << 19)) != 0U);
    c.tmoPresent     = ((capA & (1U << 20)) != 0U);
    c.csc10Present   = ((capA & (1U << 22)) != 0U);
    c.csc11Present   = ((capA & (1U << 24)) != 0U);
    if (c.scalerPresent) {
        const uint32_t capD = io.read32(io.ctx, regFeSwPrecompWinPipeHdrCapD(w));
        const uint32_t capF = io.read32(io.ctx, regFeSwPrecompWinPipeHdrCapF(w));
        c.maxVDownscale = ((capD & (1U << 28)) != 0U) ? 4U : 2U;
        c.maxHDownscale = ((capD & (1U << 30)) != 0U) ? 4U : 2U;
        const uint32_t p2 = capF & 0xFFFFU;
        const uint32_t p5 = (capF >> 16) & 0xFFFFU;
        c.maxPixels2Tap = p2 ? p2 : 4096U;
        c.maxPixels5Tap = p5 ? p5 : c.maxPixels2Tap;
    }
    return c;
}

struct CscMatrix3x4 {
    uint32_t coeff[12]; // Row-major 3x4 21-bit signed coefficients (S5.16 in [20:0])
};

static constexpr CscMatrix3x4 kCscIdentity = {{
    0x010000U, 0x000000U, 0x000000U, 0x000000U,
    0x000000U, 0x010000U, 0x000000U, 0x000000U,
    0x000000U, 0x000000U, 0x010000U, 0x000000U,
}};

// NVC67D OCSC0 +1/2048 output rounding fix (WAR bug 2267663, nvkms-evo3.c:2024 & nvCscCoefConvertS514):
// Restores exact bit-for-bit UNORM -> FP16 (i/1024) -> UNORM (DIRECT10 non-interpolated) identity.
static constexpr CscMatrix3x4 kOcsc0OutputRoundingFix = {{
    0x010000U, 0x000000U, 0x000000U, 0x000020U,
    0x000000U, 0x010000U, 0x000000U, 0x000020U,
    0x000000U, 0x000000U, 0x010000U, 0x000020U,
}};

// Exact NVC67E FMT YUV->RGB S5.16 matrices (nvkms-evo3.c:94-243; channel order is {Cr/V, Y, Cb/U, 1}).
// Note: 8bpc and 10bpc share identical Limited-range coefficients in nvkms FMTMatrix[].
static constexpr CscMatrix3x4 kFmtBt601Limited = {{
    0x019A29U, 0x012B3CU, 0x000000U, 0x1F2038U,
    0x1F2F14U, 0x012B3CU, 0x1F9B52U, 0x008819U,
    0x000000U, 0x012B3CU, 0x020668U, 0x1EEA18U,
}};
static constexpr CscMatrix3x4 kFmtBt601Full8 = {{
    0x01684CU, 0x0100FDU, 0x000000U, 0x1F4D42U,
    0x1F487AU, 0x0100FDU, 0x1FA790U, 0x0086EBU,
    0x000000U, 0x0100FDU, 0x01C762U, 0x1F1E16U,
}};
static constexpr CscMatrix3x4 kFmtBt601Full10 = {{
    0x01673EU, 0x01003CU, 0x000000U, 0x1F4CBBU,
    0x1F4903U, 0x01003CU, 0x1FA7D2U, 0x008751U,
    0x000000U, 0x01003CU, 0x01C60CU, 0x1F1D6BU,
}};

static constexpr CscMatrix3x4 kFmtBt709Limited = {{
    0x01CCB7U, 0x012B3CU, 0x000000U, 0x1F06F1U,
    0x1F770CU, 0x012B3CU, 0x1FC933U, 0x004D2DU,
    0x000000U, 0x012B3CU, 0x021EDDU, 0x1EDDDEU,
}};
static constexpr CscMatrix3x4 kFmtBt709Full8 = {{
    0x0194B4U, 0x0100FDU, 0x000000U, 0x1F373AU,
    0x1F87B3U, 0x0100FDU, 0x1FCFDCU, 0x005390U,
    0x000000U, 0x0100FDU, 0x01DCDEU, 0x1F136EU,
}};
static constexpr CscMatrix3x4 kFmtBt709Full10 = {{
    0x019385U, 0x01003CU, 0x000000U, 0x1F36A3U,
    0x1F880DU, 0x01003CU, 0x1FD000U, 0x0053CFU,
    0x000000U, 0x01003CU, 0x01DB78U, 0x1F12BBU,
}};

static constexpr CscMatrix3x4 kFmtBt2020Limited = {{
    0x01AF66U, 0x012B3CU, 0x000000U, 0x1F1599U,
    0x1F58D9U, 0x012B3CU, 0x1FCFDCU, 0x0058F2U,
    0x000000U, 0x012B3CU, 0x022669U, 0x1EDA18U,
}};
static constexpr CscMatrix3x4 kFmtBt2020Full8 = {{
    0x017AF4U, 0x0100FDU, 0x000000U, 0x1F4401U,
    0x1F6D2BU, 0x0100FDU, 0x1FD5B6U, 0x005DD2U,
    0x000000U, 0x0100FDU, 0x01E37FU, 0x1F1024U,
}};
static constexpr CscMatrix3x4 kFmtBt2020Full10 = {{
    0x0179D8U, 0x01003CU, 0x000000U, 0x1F4372U,
    0x1F6D99U, 0x01003CU, 0x1FD5D6U, 0x005E19U,
    0x000000U, 0x01003CU, 0x01E214U, 0x1F0F6EU,
}};

static constexpr inline const CscMatrix3x4 &selectYuvFmtMatrix(uint16_t matrix, bool tenBit, bool fullRange) {
    if (matrix == 601U) {
        return !fullRange ? kFmtBt601Limited : (tenBit ? kFmtBt601Full10 : kFmtBt601Full8);
    }
    if (matrix == 2020U) {
        return !fullRange ? kFmtBt2020Limited : (tenBit ? kFmtBt2020Full10 : kFmtBt2020Full8);
    }
    return !fullRange ? kFmtBt709Limited : (tenBit ? kFmtBt709Full10 : kFmtBt709Full8);
}

// Precomp CSC0 / CSC1 ICtCp perceptual scaling & gamut matrices (nvkms-evo3.c:594-649).
static constexpr CscMatrix3x4 kCscRec2020RgbToLms = {{
    0x00697CU, 0x008620U, 0x001064U, 0x000000U,
    0x002AA8U, 0x00B86CU, 0x001CE8U, 0x000000U,
    0x00062CU, 0x001354U, 0x00E684U, 0x000000U,
}};
static constexpr CscMatrix3x4 kCscRec709RgbToLms = {{
    0x004BB8U, 0x009F84U, 0x0014C8U, 0x000000U,
    0x0027FCU, 0x00BA2CU, 0x001DD4U, 0x000000U,
    0x0008FCU, 0x002818U, 0x00CEF0U, 0x000000U,
}};
static constexpr CscMatrix3x4 kCscLmsToIctcp = {{
    0x0460D0U, 0x1BC120U, 0x1FDE10U, 0x008000U,
    0x008000U, 0x008000U, 0x000000U, 0x000000U,
    0x019D20U, 0x1CAD30U, 0x01B5B0U, 0x008000U,
}};
static constexpr CscMatrix3x4 kCscIctcpToLms = {{
    0x001C6CU, 0x010000U, 0x000234U, 0x1FF0B0U,
    0x1FE394U, 0x010000U, 0x1FFDCCU, 0x000F50U,
    0x1FADECU, 0x010000U, 0x008F5EU, 0x1FE15BU,
}};
static constexpr CscMatrix3x4 kCscLmsToRec709Rgb = {{
    0x062C48U, 0x1AADF4U, 0x0025A8U, 0x000000U,
    0x1EAD18U, 0x028F64U, 0x1FC390U, 0x000000U,
    0x1FFD00U, 0x1FBC34U, 0x0146C4U, 0x000000U,
}};
// Unscaled Rec.2020 -> Rec.709 linear gamut matrix (S5.14 in [20:2], rows sum to 0x10000 D65 unity).
static constexpr CscMatrix3x4 kCscRec2020ToRec709Rgb = {{
    0x01A918U, 0x1F6990U, 0x1FED58U, 0x000000U,
    0x1FE020U, 0x012204U, 0x1FFDDCU, 0x000000U,
    0x1FFB5CU, 0x1FE640U, 0x011E64U, 0x000000U,
}};

// 5-tap Precomp Input Scaler filter kernel table: 3 ratios (1x, 2x, 4x) x 16 phases x 4 taps (nvkms-evo3.c:481-532).
static constexpr int16_t kScalerTaps5Coeff[3][16][4] = {
    {
        { 0,   0, -16, 144}, { 0,  -5,   5,   0}, { 0,  -9,  11,   0}, {-1, -12,  18,  -1},
        {-1, -15,  25,  -1}, {-1, -18,  33,  -2}, {-2, -20,  42,  -3}, {-2, -21,  51,  -3},
        {-3, -22,  60,  -5}, {-3, -22,  70,  -6}, {-4, -22,  81,  -7}, {-4, -22,  91,  -9},
        {-5, -21, 102, -10}, {-5, -20, 113, -12}, {-5, -19, 125, -13}, {-6, -18, 136, -15},
    },
    {
        { 3,  60,  20, 108}, { 3,  57,  63,   4}, { 2,  54,  66,   4}, { 2,  51,  69,   5},
        { 2,  48,  72,   6}, { 1,  45,  75,   7}, { 1,  43,  78,   7}, { 1,  40,  81,   8},
        { 1,  37,  84,   9}, { 0,  35,  88,  10}, { 0,  33,  91,  12}, { 0,  30,  94,  13},
        { 0,  28,  97,  14}, { 0,  26,  99,  16}, { 0,  24, 102,  17}, { 0,  22, 105,  19},
    },
    {
        { 4,  62,  23, 105}, { 4,  59,  64,   5}, { 3,  56,  67,   6}, { 3,  53,  70,   7},
        { 2,  51,  73,   8}, { 2,  48,  76,   8}, { 2,  45,  79,   9}, { 1,  43,  81,  10},
        { 1,  40,  84,  12}, { 1,  38,  87,  13}, { 1,  36,  90,  14}, { 0,  34,  92,  15},
        { 0,  31,  95,  17}, { 0,  29,  97,  18}, { 0,  27, 100,  20}, { 0,  25, 102,  22},
    },
};

// Precomp CSC0LUT (OetfPQ512: 33 segments, 336 entries) & CSC1LUT / HDR10 ILUT (EotfPQ512: 64 segments, 507 entries)
// Verified verbatim against nvkms-evo3.c:655-727.
static constexpr uint8_t kOetfPq512SegSizesLog2[33] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 2, 2, 3, 3,
    3, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5,
    5,
};

static constexpr uint16_t kOetfPq512Entries[336] = {
    0x0000, 0x000C, 0x0014, 0x001C, 0x0028, 0x003C, 0x005C, 0x008C, 0x00D0, 0x0134, 0x0184, 0x01C8, 0x0238, 0x029C, 0x033C, 0x03C4,
    0x043C, 0x04A4, 0x0504, 0x0560, 0x0600, 0x0690, 0x0714, 0x078C, 0x07FC, 0x0864, 0x08C8, 0x0924, 0x0980, 0x09D4, 0x0A24, 0x0A70,
    0x0B04, 0x0B90, 0x0C10, 0x0C88, 0x0CFC, 0x0D68, 0x0DD4, 0x0E38, 0x0EF4, 0x0FA4, 0x1048, 0x10E4, 0x1174, 0x1200, 0x1284, 0x1304,
    0x13F4, 0x14D0, 0x159C, 0x165C, 0x1714, 0x17C0, 0x1864, 0x1900, 0x1A28, 0x1B34, 0x1C30, 0x1D1C, 0x1DFC, 0x1ECC, 0x1F94, 0x2050,
    0x2104, 0x21B0, 0x2258, 0x22F8, 0x2390, 0x2424, 0x24B4, 0x2540, 0x25C4, 0x2648, 0x26C4, 0x2740, 0x27B8, 0x282C, 0x289C, 0x290C,
    0x29E0, 0x2AAC, 0x2B70, 0x2C2C, 0x2CE0, 0x2D90, 0x2E38, 0x2ED8, 0x2F74, 0x300C, 0x30A0, 0x3130, 0x31BC, 0x3244, 0x32C8, 0x3348,
    0x3440, 0x352C, 0x360C, 0x36E4, 0x37B4, 0x387C, 0x393C, 0x39F8, 0x3AA8, 0x3B58, 0x3C00, 0x3CA4, 0x3D44, 0x3DDC, 0x3E74, 0x3F04,
    0x401C, 0x4128, 0x4228, 0x431C, 0x4408, 0x44E8, 0x45C4, 0x4694, 0x475C, 0x4820, 0x48DC, 0x4994, 0x4A48, 0x4AF4, 0x4B9C, 0x4C3C,
    0x4D78, 0x4EA0, 0x4FBC, 0x50CC, 0x51D0, 0x52CC, 0x53BC, 0x54A0, 0x5580, 0x5658, 0x5728, 0x57F0, 0x58B4, 0x5974, 0x5A2C, 0x5ADC,
    0x5C34, 0x5D7C, 0x5EB4, 0x5FDC, 0x60F4, 0x6204, 0x630C, 0x6404, 0x64F8, 0x65E0, 0x66C4, 0x679C, 0x6870, 0x693C, 0x6A04, 0x6AC4,
    0x6C38, 0x6D94, 0x6EE4, 0x7020, 0x7150, 0x7274, 0x738C, 0x7498, 0x7598, 0x7694, 0x7784, 0x786C, 0x794C, 0x7A24, 0x7AF8, 0x7BC4,
    0x7D50, 0x7EC4, 0x8024, 0x8174, 0x82B4, 0x83E8, 0x850C, 0x8628, 0x8738, 0x883C, 0x8938, 0x8A2C, 0x8B18, 0x8BFC, 0x8CD8, 0x8DB0,
    0x8F4C, 0x90D0, 0x9240, 0x939C, 0x94EC, 0x962C, 0x975C, 0x9880, 0x999C, 0x9AAC, 0x9BB0, 0x9CAC, 0x9DA0, 0x9E8C, 0x9F70, 0xA04C,
    0xA1F4, 0xA384, 0xA500, 0xA664, 0xA7BC, 0xA904, 0xAA3C, 0xAB6C, 0xAC8C, 0xADA0, 0xAEAC, 0xAFAC, 0xB0A4, 0xB194, 0xB27C, 0xB360,
    0xB510, 0xB6A4, 0xB824, 0xB994, 0xBAF0, 0xBC3C, 0xBD78, 0xBEA8, 0xBFCC, 0xC0E4, 0xC1F0, 0xC2F4, 0xC3F0, 0xC4E4, 0xC5CC, 0xC6B0,
    0xC78C, 0xC860, 0xC930, 0xC9F8, 0xCABC, 0xCB7C, 0xCC38, 0xCCEC, 0xCD9C, 0xCE48, 0xCEF0, 0xCF94, 0xD034, 0xD0D4, 0xD16C, 0xD200,
    0xD294, 0xD324, 0xD3B4, 0xD43C, 0xD4C4, 0xD54C, 0xD5CC, 0xD650, 0xD6CC, 0xD748, 0xD7C4, 0xD83C, 0xD8B0, 0xD924, 0xD994, 0xDA08,
    0xDAE0, 0xDBB4, 0xDC84, 0xDD4C, 0xDE10, 0xDECC, 0xDF84, 0xE038, 0xE0E8, 0xE194, 0xE238, 0xE2DC, 0xE37C, 0xE418, 0xE4B0, 0xE544,
    0xE5D4, 0xE664, 0xE6F0, 0xE778, 0xE800, 0xE884, 0xE904, 0xE984, 0xEA00, 0xEA7C, 0xEAF4, 0xEB68, 0xEBDC, 0xEC50, 0xECC0, 0xED30,
    0xEE08, 0xEED8, 0xEFA4, 0xF068, 0xF128, 0xF1E4, 0xF298, 0xF348, 0xF3F4, 0xF49C, 0xF540, 0xF5E0, 0xF67C, 0xF714, 0xF7A8, 0xF83C,
    0xF8CC, 0xF958, 0xF9E0, 0xFA68, 0xFAEC, 0xFB6C, 0xFBE8, 0xFC64, 0xFCE0, 0xFD58, 0xFDCC, 0xFE40, 0xFEB4, 0xFF24, 0xFF90, 0xFFFC,
};

static constexpr uint8_t kEotfPq512SegSizesLog2[64] = {
    6, 6, 4, 4, 4, 3, 4, 3, 3, 3, 2, 2, 2, 3, 3, 2,
    2, 2, 2, 2, 3, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    6, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 2, 2, 1, 2,
    2, 1, 1, 2, 2, 2, 2, 1, 2, 1, 1, 2, 1, 4, 2, 2,
};

static constexpr uint16_t kEotfPq512Entries[507] = {
    0x0000, 0x0001, 0x0003, 0x0005, 0x0008, 0x000C, 0x0011, 0x0016, 0x001B, 0x0022, 0x0028, 0x002F, 0x0037, 0x003F, 0x0048, 0x0051,
    0x005A, 0x0064, 0x006F, 0x007A, 0x0085, 0x0091, 0x009E, 0x00AB, 0x00B8, 0x00C6, 0x00D4, 0x00E3, 0x00F3, 0x0102, 0x0113, 0x0123,
    0x0135, 0x0146, 0x0158, 0x016B, 0x017E, 0x0192, 0x01A6, 0x01BB, 0x01D0, 0x01E5, 0x01FC, 0x0212, 0x0229, 0x0241, 0x0259, 0x0272,
    0x028B, 0x02A4, 0x02BE, 0x02D9, 0x02F4, 0x0310, 0x032C, 0x0349, 0x0366, 0x0384, 0x03A2, 0x03C1, 0x03E0, 0x0400, 0x0421, 0x0442,
    0x0463, 0x0485, 0x04A8, 0x04CB, 0x04EF, 0x0513, 0x0538, 0x055D, 0x0583, 0x05AA, 0x05D1, 0x05F9, 0x0621, 0x064A, 0x0673, 0x069D,
    0x06C7, 0x06F3, 0x071E, 0x074B, 0x0777, 0x07A5, 0x07D3, 0x0801, 0x0819, 0x0830, 0x0849, 0x0861, 0x087A, 0x0893, 0x08AD, 0x08C7,
    0x08E1, 0x08FB, 0x0916, 0x0931, 0x094C, 0x0968, 0x0984, 0x09A0, 0x09BD, 0x09DA, 0x09F7, 0x0A15, 0x0A33, 0x0A51, 0x0A70, 0x0A8F,
    0x0AAE, 0x0ACE, 0x0AEE, 0x0B0E, 0x0B2F, 0x0B50, 0x0B71, 0x0B93, 0x0BB5, 0x0BD7, 0x0BFA, 0x0C0F, 0x0C20, 0x0C32, 0x0C44, 0x0C56,
    0x0C69, 0x0CB5, 0x0D03, 0x0D55, 0x0DA9, 0x0E01, 0x0E5B, 0x0EB9, 0x0F1B, 0x0F7F, 0x0FE7, 0x1029, 0x1061, 0x109A, 0x10D5, 0x1111,
    0x1150, 0x1190, 0x11D3, 0x1217, 0x125E, 0x12A6, 0x12F0, 0x133D, 0x138B, 0x13DC, 0x1417, 0x1442, 0x146D, 0x149A, 0x14C8, 0x14F7,
    0x1527, 0x1558, 0x158B, 0x15BF, 0x15F4, 0x162A, 0x1662, 0x169B, 0x16D5, 0x1711, 0x174E, 0x178C, 0x17CC, 0x1806, 0x1828, 0x184A,
    0x186D, 0x18B4, 0x18FF, 0x194D, 0x199E, 0x19F3, 0x1A4B, 0x1AA7, 0x1B06, 0x1B37, 0x1B69, 0x1B9B, 0x1BCF, 0x1C02, 0x1C1D, 0x1C38,
    0x1C54, 0x1C70, 0x1C8D, 0x1CAB, 0x1CC9, 0x1CE7, 0x1D06, 0x1D26, 0x1D46, 0x1D88, 0x1DCC, 0x1E13, 0x1E5C, 0x1EA8, 0x1EF6, 0x1F47,
    0x1F9A, 0x1FF1, 0x2025, 0x2053, 0x2082, 0x20B3, 0x20E6, 0x211A, 0x214F, 0x2187, 0x21C0, 0x21FA, 0x2237, 0x2275, 0x22B5, 0x22F7,
    0x233B, 0x23C9, 0x2430, 0x247F, 0x24D3, 0x252B, 0x2589, 0x25EB, 0x2653, 0x26C1, 0x2734, 0x27AD, 0x2817, 0x2838, 0x285A, 0x287C,
    0x28A0, 0x28C5, 0x28EA, 0x2911, 0x2938, 0x2960, 0x298A, 0x29B4, 0x29DF, 0x2A0C, 0x2A39, 0x2A68, 0x2A98, 0x2AFA, 0x2B62, 0x2BCE,
    0x2C20, 0x2C5B, 0x2C99, 0x2CDA, 0x2D1E, 0x2D65, 0x2DB0, 0x2DFD, 0x2E4E, 0x2EA3, 0x2EFC, 0x2F58, 0x2FB8, 0x300E, 0x3043, 0x307A,
    0x30B3, 0x30D0, 0x30EE, 0x310D, 0x312C, 0x314C, 0x316D, 0x318E, 0x31B0, 0x31D3, 0x31F6, 0x321A, 0x323F, 0x3265, 0x328B, 0x32B2,
    0x32DA, 0x332D, 0x3383, 0x33DC, 0x341D, 0x344D, 0x347F, 0x34B4, 0x34EA, 0x3523, 0x355E, 0x359B, 0x35DB, 0x361D, 0x3662, 0x36A9,
    0x36F3, 0x3740, 0x3791, 0x37E4, 0x381D, 0x384A, 0x3879, 0x38A9, 0x38DB, 0x3910, 0x3946, 0x397E, 0x39B8, 0x39F5, 0x3A34, 0x3A75,
    0x3AB9, 0x3AFF, 0x3B48, 0x3B94, 0x3BE2, 0x3C1A, 0x3C44, 0x3C70, 0x3C9D, 0x3CA0, 0x3CA3, 0x3CA6, 0x3CA9, 0x3CAC, 0x3CAF, 0x3CB1,
    0x3CB4, 0x3CB7, 0x3CBA, 0x3CBD, 0x3CC0, 0x3CC3, 0x3CC6, 0x3CC9, 0x3CCC, 0x3CCF, 0x3CD2, 0x3CD5, 0x3CD8, 0x3CDB, 0x3CDE, 0x3CE1,
    0x3CE4, 0x3CE7, 0x3CEA, 0x3CEE, 0x3CF1, 0x3CF4, 0x3CF7, 0x3CFA, 0x3CFD, 0x3D00, 0x3D03, 0x3D06, 0x3D09, 0x3D0D, 0x3D10, 0x3D13,
    0x3D16, 0x3D19, 0x3D1C, 0x3D20, 0x3D23, 0x3D26, 0x3D29, 0x3D2C, 0x3D30, 0x3D33, 0x3D36, 0x3D39, 0x3D3D, 0x3D40, 0x3D43, 0x3D46,
    0x3D4A, 0x3D4D, 0x3D50, 0x3D54, 0x3D57, 0x3D5A, 0x3D5D, 0x3D61, 0x3D64, 0x3D9B, 0x3DD3, 0x3E0D, 0x3E4A, 0x3E89, 0x3ECA, 0x3F0E,
    0x3F54, 0x3F9C, 0x3FE8, 0x401B, 0x4043, 0x406D, 0x4099, 0x40C6, 0x40F4, 0x4124, 0x4156, 0x418A, 0x41C0, 0x41F8, 0x4232, 0x426D,
    0x42AB, 0x42EB, 0x432E, 0x4373, 0x43BA, 0x4428, 0x4479, 0x44D0, 0x452D, 0x4591, 0x45FC, 0x466F, 0x46EB, 0x472C, 0x476F, 0x47B5,
    0x47FE, 0x4824, 0x484B, 0x4874, 0x489D, 0x48F5, 0x4954, 0x4986, 0x49B9, 0x49EF, 0x4A26, 0x4A5F, 0x4A9B, 0x4AD9, 0x4B19, 0x4B9F,
    0x4C18, 0x4C66, 0x4CBA, 0x4CE6, 0x4D13, 0x4D43, 0x4D74, 0x4DA7, 0x4DDC, 0x4E12, 0x4E4B, 0x4E86, 0x4EC3, 0x4F02, 0x4F44, 0x4F88,
    0x4FCE, 0x500C, 0x5032, 0x5082, 0x50D8, 0x5106, 0x5135, 0x5166, 0x5199, 0x5205, 0x5278, 0x52F5, 0x537C, 0x53C3, 0x5406, 0x542D,
    0x5454, 0x54A9, 0x5503, 0x550F, 0x551B, 0x5527, 0x5533, 0x5540, 0x554C, 0x5559, 0x5565, 0x5572, 0x557F, 0x558C, 0x5599, 0x55A7,
    0x55B4, 0x55C1, 0x55CF, 0x5607, 0x5641, 0x567E, 0x56BC, 0x56FE, 0x5741, 0x5788, 0x57D1,
};

// Pure-integer IEEE-754 half-precision generator for i / 1024.0 (0 <= i <= 1023).
// Matches nv-softfloat.h::nvUnorm10ToFp16(i) bit-for-bit without any FP instructions.
static constexpr inline uint16_t unorm10ToFp16Bits(uint32_t i) {
    if (i == 0U) return 0x0000U;
    if (i >= 1024U) return 0x3C00U; // 1.0
    uint32_t msb = 0U;
    for (uint32_t v = i >> 1; v != 0U; v >>= 1) ++msb;
    const uint32_t exp  = msb + 5U; // bias(15) - 10 + msb
    const uint32_t mant = (i ^ (1U << msb)) << (10U - msb);
    return static_cast<uint16_t>((exp << 10) | mant);
}

// Populate the 32 KiB shared resident LUT buffer:
//   +0x0000: Identity FP16 ILUT (32B zero VSS header + 1025 x 8B {R,G,B,0})
//   +0x3000: PQ EOTF HDR10 ILUT (32B 64-seg VSS header + 508 x 8B {R,G,B,0})
//   +0x4000: Identity UNORM16 OLUT (32B zero VSS header + 1025 x 8B {R,G,B,0})
static inline void buildAllDisplayLuts(uint8_t *lutBuf32KiB) {
    if (!lutBuf32KiB) return;
    __builtin_memset(lutBuf32KiB, 0, kLutTotalBytes);

    // 1. Identity FP16 ILUT at +0x0000 (EvoSetupIdentityBaseLutC5)
    auto *ilut = reinterpret_cast<uint16_t *>(lutBuf32KiB + kLutOffIlutIdentity + 32U);
    for (uint32_t i = 0U; i <= 1024U; ++i) {
        const uint16_t h = unorm10ToFp16Bits(i < 1024U ? i : 1023U);
        ilut[i * 4U + 0U] = h;
        ilut[i * 4U + 1U] = h;
        ilut[i * 4U + 2U] = h;
        ilut[i * 4U + 3U] = 0U;
    }

    // 2. PQ EOTF HDR10 ILUT at +0x3000 (EvoSetupPQEotfBaseLutC5)
    uint8_t *pqBase = lutBuf32KiB + kLutOffIlutPqEotf;
    for (uint32_t hIdx = 0U; hIdx < 4U; ++hIdx) {
        uint64_t vssWord = 0ULL;
        for (uint32_t s = 0U; s < 16U; ++s) {
            vssWord |= (static_cast<uint64_t>(kEotfPq512SegSizesLog2[hIdx * 16U + s] & 0x7U) << (s * 3U));
        }
        __builtin_memcpy(pqBase + hIdx * 8U, &vssWord, sizeof(vssWord));
    }
    auto *pqEntries = reinterpret_cast<uint16_t *>(pqBase + 32U);
    for (uint32_t i = 0U; i <= 507U; ++i) {
        const uint16_t e = kEotfPq512Entries[i < 507U ? i : 506U];
        pqEntries[i * 4U + 0U] = e;
        pqEntries[i * 4U + 1U] = e;
        pqEntries[i * 4U + 2U] = e;
        pqEntries[i * 4U + 3U] = 0U;
    }

    // 3. Identity UNORM16 OLUT at +0x4000 (EvoSetupIdentityOutputLutC5)
    auto *olut = reinterpret_cast<uint16_t *>(lutBuf32KiB + kLutOffOlutIdentity + 32U);
    for (uint32_t i = 0U; i <= 1024U; ++i) {
        const uint16_t v = static_cast<uint16_t>((i < 1024U ? i : 1023U) << 6);
        olut[i * 4U + 0U] = v;
        olut[i * 4U + 1U] = v;
        olut[i * 4U + 2U] = v;
        olut[i * 4U + 3U] = 0U;
    }
}

// Compute NVC67D_WINDOW_SET_WINDOW_USAGE_BOUNDS_MAX_PIXELS_FETCHED_PER_LINE
// matching nvkms nvGetMaxPixelsFetchedPerLine(viewportInWidth, maxHDownscaleU6_10).
static constexpr inline uint32_t computeMaxPixelsFetchedPerLine(uint32_t viewportWidth,
                                                                uint32_t maxHDownscaleU6_10,
                                                                uint32_t hwTapCapPixels) {
    const uint64_t scaled = ((static_cast<uint64_t>(viewportWidth + 14U) * maxHDownscaleU6_10) + 1023ULL) >> 10;
    uint32_t pixels = static_cast<uint32_t>(scaled + 8ULL);
    if (hwTapCapPixels > 0U && pixels > hwTapCapPixels) {
        pixels = hwTapCapPixels;
    }
    if (pixels > orin_disp::kCoreWinUsageMaxPixelsMask) {
        pixels = orin_disp::kCoreWinUsageMaxPixelsMask;
    }
    return pixels;
}

} // namespace orin_disp
