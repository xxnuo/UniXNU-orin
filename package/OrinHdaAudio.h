// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Shared C ABI (included by hal/OrinAudioPlugIn.c and package/OrinHdaAudio.cpp)
// plus host-testable Tegra234 HDA DisplayPort/HDMI audio core (C++20, no STL,
// no exceptions, no RTTI, no floating point).
//
// Hardware facts verified against /home/xxnuo/projects/nv-tegra/:
//   - sound/pci/hda/hda_tegra.c (tegra234_data, hda_tegra_init, HDA_BAR0=0x8000,
//     input_stream=false -> SDO0 at index 4 / offset 0x100)
//   - sound/pci/hda/patch_hdmi.c (patch_tegra234_hdmi, dp_mst=true,
//     dyn_pin_out=true, hdmi_intr_trig_ctrl=true, nv_dp_workaround=true,
//     NVIDIA_SET_HOST_INTR=0xf80, NVIDIA_GET/SET_SCRATCH0=0xfa6..0xfaa)
//   - arch/arm64/boot/dts/nvidia/tegra234.dtsi + tegra234-{clock,reset,powergate,mc}.h

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ORIN_AUDIO_CLASS            "OrinHdaAudio"
#define ORIN_AUDIO_USERCLIENT_CLASS "OrinHdaAudioUserClient"
#define ORIN_AUDIO_MAGIC            0x4F484441u /* 'OHDA' */
#define ORIN_AUDIO_VERSION          1u

#define ORIN_AUDIO_RATE             48000u
#define ORIN_AUDIO_CHANNELS         2u
#define ORIN_AUDIO_SAMPLE_BITS      16u
#define ORIN_AUDIO_FRAME_BYTES      (ORIN_AUDIO_CHANNELS * (ORIN_AUDIO_SAMPLE_BITS / 8u)) /* 4 */
#define ORIN_AUDIO_PERIOD_FRAMES    1024u /* 4096 B BDLE = 21.33 ms, never crosses 4 KiB */
#define ORIN_AUDIO_RING_FRAMES      16384u /* 65536 B = 4 x 16 KiB pages = 16 x 4 KiB BDLEs, 341.33 ms */
#define ORIN_AUDIO_RING_BYTES       (ORIN_AUDIO_RING_FRAMES * ORIN_AUDIO_FRAME_BYTES)
#define ORIN_AUDIO_LEAD_FRAMES      2048u /* 42.67 ms write-ahead / safety offset */
#define ORIN_AUDIO_LATENCY_FRAMES   ORIN_AUDIO_PERIOD_FRAMES
#define ORIN_AUDIO_CTRL_BYTES       16384u

enum OrinAudioMemoryType {
    OrinAudioMemoryControl = 0,
    OrinAudioMemoryOutput  = 1,
};

enum OrinAudioSelector {
    OrinAudioStartOutput = 0,
    OrinAudioStopOutput  = 1,
    OrinAudioGetStatus   = 2,
};

enum OrinAudioStateBits {
    OrinAudioStateOutputRunning = 1u << 0,
    OrinAudioStateHwReady       = 1u << 1,
    OrinAudioStateSinkReady     = 1u << 2,
    OrinAudioStateOutputMuted   = 1u << 3,
};

typedef struct OrinAudioControl {
    uint32_t magic;
    uint32_t version;
    uint32_t rate;
    uint32_t channels;
    uint32_t sample_bits;
    uint32_t period_frames;
    uint32_t ring_frames;
    uint32_t lead_frames;
    uint32_t zero_period_frames;
    uint32_t latency_frames;
    volatile uint32_t state;
    volatile uint32_t volume_gain_q24;
    uint64_t ticks_per_frame_q32;
    volatile uint32_t out_seq;          /* seqlock: odd while updating out_anchor_host */
    volatile uint32_t reserved0;
    volatile uint64_t out_anchor_host;
    volatile uint64_t out_written;      /* HAL: sample time past last written frame */
    volatile uint64_t out_consumed;     /* kernel: sample time past last consumed & cleared frame */
    volatile uint64_t out_written_host;
    volatile uint64_t out_frames;
    volatile uint32_t out_underruns;
    volatile uint32_t out_late_drops;
    volatile uint32_t out_irqs;
    volatile uint32_t hw_lpib;
    volatile uint32_t codec_addr;
    volatile uint32_t codec_vendor_id;
    volatile uint32_t cvt_nid;
    volatile uint32_t pin_nid;
    volatile uint32_t pin_dev_id;
    volatile uint32_t conn_type;        /* 0=HDMI, 1=DisplayPort, 0xff=unknown */
    volatile int32_t  last_status;      /* 0=OK, negative=fallback/error */
} OrinAudioControl;

#define ORIN_AUDIO_DIAG_OFFSET 2048u
#define ORIN_AUDIO_DIAG_SLOTS  32u

typedef struct OrinAudioDiag {
    volatile uint32_t loads;
    volatile uint32_t writes;
    volatile uint32_t io_frames;
    volatile uint32_t frames_total;
    volatile uint32_t overlaps;
    volatile uint32_t overlap_max;
    volatile uint32_t volume_milli;
    volatile uint32_t volume_sets;
    volatile uint32_t mix_peak;
    volatile uint32_t unknown_count;
    volatile uint32_t unknown_selector[ORIN_AUDIO_DIAG_SLOTS];
    volatile uint32_t unknown_where[ORIN_AUDIO_DIAG_SLOTS];
} OrinAudioDiag;

#ifdef __cplusplus
} /* extern "C" */

static_assert(sizeof(OrinAudioControl) <= ORIN_AUDIO_DIAG_OFFSET,
              "OrinAudioControl exceeds diag offset");
static_assert(ORIN_AUDIO_DIAG_OFFSET + sizeof(OrinAudioDiag) <= ORIN_AUDIO_CTRL_BYTES,
              "OrinAudioDiag exceeds control page");
static_assert((ORIN_AUDIO_RING_FRAMES & (ORIN_AUDIO_RING_FRAMES - 1u)) == 0u,
              "ORIN_AUDIO_RING_FRAMES must be a power of two");
static_assert((ORIN_AUDIO_RING_BYTES % 4096u) == 0u,
              "ORIN_AUDIO_RING_BYTES must be a multiple of 4 KiB");

namespace orin_hda {

// Verified Tegra234 HDA hardware constants (tegra234.dtsi + hda_tegra.c).
static constexpr uint64_t kHdaMmioBase         = 0x03510000ULL;
static constexpr uint32_t kHdaMmioSize         = 0x00010000U;
static constexpr uint32_t kHdaBar0Offset       = 0x00008000U;
static constexpr uint64_t kSmmuNiso0Base       = 0x12000000ULL;
static constexpr uint32_t kSmmuMapBytes        = 0x00010000U;
static constexpr uint16_t kHdaStreamId         = 0x03U;
static constexpr uint32_t kHdaSpi              = 60U;
static constexpr uint32_t kHdaIntid            = 32U + kHdaSpi; /* 92 */

// Verified Tegra234 BPMP IDs (tegra234-{powergate,clock,reset}.h).
static constexpr uint32_t kPdDisp              = 3U;
static constexpr uint32_t kClkAza2xBit         = 457U;
static constexpr uint32_t kClkAzaBit           = 458U;
static constexpr uint32_t kResetHda            = 20U;
static constexpr uint32_t kResetHdaCodec       = 21U;

// Tegra HDA IPFS / FPCI / PCI config wrapper offsets (relative to 0x03510000).
static constexpr uint32_t kRegIpfsFpciBar0     = 0x0080U;
static constexpr uint32_t kRegIpfsConfig       = 0x0180U;
static constexpr uint32_t kRegIpfsIntrMask     = 0x0188U;
static constexpr uint32_t kRegCfgCmd           = 0x1004U;
static constexpr uint32_t kRegCfgBar0          = 0x1010U;
static constexpr uint32_t kRegFpciDbgCfg2      = 0x10F4U;

static constexpr uint32_t kIpfsEnFpci          = 1U << 0;
static constexpr uint32_t kIpfsEnIntr          = 1U << 16;
static constexpr uint32_t kFpciBar0Start       = 0x0040U;

static constexpr uint32_t kCfgCmdIoSpace       = 1U << 0;
static constexpr uint32_t kCfgCmdMemSpace      = 1U << 1;
static constexpr uint32_t kCfgCmdBusMaster     = 1U << 2;
static constexpr uint32_t kCfgCmdSerr          = 1U << 8;
static constexpr uint32_t kCfgCmdDisableIntr   = 1U << 10;
static constexpr uint32_t kCfgBar0InitProgram  = 0xFFFFFFFFU;
static constexpr uint32_t kCfgBar0FinalProgram = 1U << 14;

// Standard Azalia HDA registers (relative to HDA_BAR0 = 0x8000).
static constexpr uint32_t kRegGcap             = 0x00U;
static constexpr uint16_t kGcap64Ok            = 1U << 0;
static constexpr uint32_t kRegGctl             = 0x08U;
static constexpr uint32_t kGctlReset           = 1U << 0;
static constexpr uint32_t kGctlUnsol           = 1U << 8;
static constexpr uint32_t kRegWakeEn           = 0x0CU;
static constexpr uint32_t kRegStateSts         = 0x0EU;
static constexpr uint16_t kStateStsMask        = 0x7FFFU;
static constexpr uint32_t kRegIntCtl           = 0x20U;
static constexpr uint32_t kRegIntSts           = 0x24U;
static constexpr uint32_t kIntAllStream        = 0xFFU;
static constexpr uint32_t kIntCtrlEn           = 1U << 30;
static constexpr uint32_t kIntGlobalEn         = 1U << 31;
static constexpr uint32_t kRegWallClk          = 0x30U;

static constexpr uint32_t kRegCorbLBase        = 0x40U;
static constexpr uint32_t kRegCorbUBase        = 0x44U;
static constexpr uint32_t kRegCorbWp           = 0x48U;
static constexpr uint32_t kRegCorbRp           = 0x4AU;
static constexpr uint16_t kCorbRpRst           = 1U << 15;
static constexpr uint32_t kRegCorbCtl          = 0x4CU;
static constexpr uint8_t  kCorbCtlRun          = 1U << 1;
static constexpr uint32_t kRegCorbSts          = 0x4DU;
static constexpr uint32_t kRegCorbSize         = 0x4EU;

static constexpr uint32_t kRegRirbLBase        = 0x50U;
static constexpr uint32_t kRegRirbUBase        = 0x54U;
static constexpr uint32_t kRegRirbWp           = 0x58U;
static constexpr uint16_t kRirbWpRst           = 1U << 15;
static constexpr uint32_t kRegRintCnt          = 0x5AU;
static constexpr uint32_t kRegRirbCtl          = 0x5CU;
static constexpr uint8_t  kRirbCtlIrqEn        = 1U << 0;
static constexpr uint8_t  kRirbCtlDmaEn        = 1U << 1;
static constexpr uint32_t kRegRirbSts          = 0x5DU;
static constexpr uint8_t  kRirbStsIrq          = 1U << 0;
static constexpr uint8_t  kRirbStsOverrun      = 1U << 2;
static constexpr uint8_t  kRirbStsMask         = 0x05U;
static constexpr uint32_t kRegRirbSize         = 0x5EU;

static constexpr uint32_t kRegDplBase          = 0x70U;
static constexpr uint32_t kRegDpuBase          = 0x74U;
static constexpr uint32_t kDplBaseEnable       = 1U << 0;

// Stream descriptor offsets (SDI0=0x80, ..., SDO0=0x100 on Tegra234).
static constexpr uint32_t kRegSdBase           = 0x80U;
static constexpr uint32_t kRegSdStride         = 0x20U;
static constexpr uint32_t kTegra234Sdo0Index   = 4U;
static constexpr uint32_t kSdCtl               = 0x00U;
static constexpr uint32_t kSdSts               = 0x03U;
static constexpr uint32_t kSdLpib              = 0x04U;
static constexpr uint32_t kSdCbl               = 0x08U;
static constexpr uint32_t kSdLvi               = 0x0CU;
static constexpr uint32_t kSdFifoSize          = 0x10U;
static constexpr uint32_t kSdFormat            = 0x12U;
static constexpr uint32_t kSdBdlPl             = 0x18U;
static constexpr uint32_t kSdBdlPu             = 0x1CU;

static constexpr uint32_t kSdCtlReset          = 1U << 0;
static constexpr uint32_t kSdCtlRun            = 1U << 1;
static constexpr uint32_t kSdCtlTagShift       = 20U;
static constexpr uint32_t kSdCtlTagMask        = 0xFU << kSdCtlTagShift;
static constexpr uint8_t  kSdIntComplete       = 1U << 2;
static constexpr uint8_t  kSdIntFifoErr        = 1U << 3;
static constexpr uint8_t  kSdIntDescErr        = 1U << 4;
static constexpr uint8_t  kSdIntMask           = kSdIntComplete | kSdIntFifoErr | kSdIntDescErr;

static constexpr uint32_t kMaxCorbEntries      = 256U;
static constexpr uint32_t kMaxRirbEntries      = 256U;
static constexpr uint32_t kMaxBdlEntries       = 256U;
static constexpr uint32_t kBdlAlign4K          = 4096U;
static constexpr uint32_t kBdlFlagIoc          = 1U << 0;
static constexpr uint32_t kRirbExUnsolEv       = 1U << 4;
static constexpr uint32_t kMaxCodecs           = 15U;
static constexpr uint32_t kDefaultStreamTag    = 1U;
static constexpr uint32_t kTegraDmaStopDelayUs = 100U;

// Single 16 KiB physically contiguous DMA control block layout (all 128 B aligned).
static constexpr uint32_t kCorbOffset          = 0x0000U; /* 1024 B */
static constexpr uint32_t kRirbOffset          = 0x0800U; /* 2048 B */
static constexpr uint32_t kPosBufOffset        = 0x1000U; /* 128 B (16 streams x 8 B) */
static constexpr uint32_t kBdlOffset           = 0x2000U; /* 4096 B (256 x 16 B) */
static constexpr uint32_t kCtrlDmaBytes        = 16384U;

// HDA codec verbs & parameters (sound/hda_verbs.h).
static constexpr uint32_t kVerbSetStreamFormat = 0x200U;
static constexpr uint32_t kVerbSetAmpGainMute  = 0x300U;
static constexpr uint32_t kVerbSetConnectSel   = 0x701U;
static constexpr uint32_t kVerbSetPowerState   = 0x705U;
static constexpr uint32_t kVerbSetChanStreamId = 0x706U;
static constexpr uint32_t kVerbSetPinCtrl      = 0x707U;
static constexpr uint32_t kVerbSetDigiConv1    = 0x70DU;
static constexpr uint32_t kVerbSetCvtChanCount = 0x72DU;
static constexpr uint32_t kVerbSetHdmiDipIdx   = 0x730U;
static constexpr uint32_t kVerbSetHdmiDipData  = 0x731U;
static constexpr uint32_t kVerbSetHdmiDipXmit  = 0x732U;
static constexpr uint32_t kVerbSetHdmiChanSlot = 0x734U;
static constexpr uint32_t kVerbSetDeviceSel    = 0x735U;

static constexpr uint32_t kVerbParameters      = 0xF00U;
static constexpr uint32_t kVerbGetConnectList  = 0xF02U;
static constexpr uint32_t kVerbGetPinCtrl      = 0xF07U;
static constexpr uint32_t kVerbGetPinSense     = 0xF09U;
static constexpr uint32_t kVerbGetConfigDef    = 0xF1CU;
static constexpr uint32_t kVerbGetHdmiDipSize  = 0xF2EU;
static constexpr uint32_t kVerbGetHdmiEldd     = 0xF2FU;

// NVIDIA Tegra234 HDMI/DP vendor verbs (patch_hdmi.c).
static constexpr uint32_t kNvSetHostIntr       = 0xF80U;
static constexpr uint32_t kNvGetScratch0       = 0xFA6U;
static constexpr uint32_t kNvSetScratch0Byte0  = 0xFA7U;
static constexpr uint32_t kNvSetScratch0Byte1  = 0xFA8U;
static constexpr uint32_t kNvSetScratch0Byte2  = 0xFA9U;
static constexpr uint32_t kNvSetScratch0Byte3  = 0xFAAU;
static constexpr uint8_t  kNvScratchValid      = 1U << 6;
static constexpr uint8_t  kNvScratchTrigger    = 1U << 7;

static constexpr uint8_t  kParVendorId         = 0x00U;
static constexpr uint8_t  kParNodeCount        = 0x04U;
static constexpr uint8_t  kParFunctionType     = 0x05U;
static constexpr uint8_t  kParAudioWidgetCap   = 0x09U;
static constexpr uint8_t  kParPcm              = 0x0AU;
static constexpr uint8_t  kParPinCap           = 0x0CU;
static constexpr uint8_t  kParConnListLen      = 0x0EU;
static constexpr uint8_t  kParDevListLen       = 0x15U;

static constexpr uint8_t  kGrpAudioFunction    = 0x01U;
static constexpr uint32_t kWidAudOut           = 0x0U;
static constexpr uint32_t kWidPin              = 0x4U;
static constexpr uint32_t kWcapOutAmp          = 1U << 2;
static constexpr uint32_t kWcapConnList        = 1U << 8;
static constexpr uint32_t kWcapDigital         = 1U << 9;
static constexpr uint32_t kWcapTypeShift       = 20U;
static constexpr uint32_t kWcapTypeMask        = 0xFU << kWcapTypeShift;
static constexpr uint32_t kPinCapHdmi          = 1U << 7;
static constexpr uint32_t kPinCapDp            = 1U << 24;
static constexpr uint32_t kJackPortNone        = 1U;
static constexpr uint32_t kPinCtlOutEn         = 1U << 6;
static constexpr uint32_t kPinSensePresence    = 1U << 31;
static constexpr uint32_t kPinSenseEldv        = 1U << 30;
static constexpr uint32_t kAmpOutUnmute        = 0xB000U; /* SET_OUT | SET_L | SET_R | gain=0 */
static constexpr uint8_t  kDig1Enable          = 1U << 0;
static constexpr uint8_t  kDipSizeEldBuf       = 1U << 3;
static constexpr uint8_t  kDipXmitDisable      = 0x00U;
static constexpr uint8_t  kDipXmitBest         = 0xC0U;
static constexpr uint32_t kElddValid           = 1U << 31;
static constexpr uint32_t kEldFixedBytes       = 20U;
static constexpr uint32_t kEldMaxSize          = 128U;
static constexpr uint32_t kEldMaxMnl           = 16U;
static constexpr uint32_t kEldVerCea861D       = 2U;
static constexpr uint32_t kEldVerPartial       = 31U;
static constexpr uint32_t kConnTypeHdmi        = 0U;
static constexpr uint32_t kConnTypeDp          = 1U;
static constexpr uint32_t kCeaFmtLpcm          = 1U;
static constexpr uint32_t kDevListLenMask      = 0x3FU;

static constexpr uint16_t kFmtBase48K          = 0U << 14;
static constexpr uint16_t kFmtBase44K          = 1U << 14;
static constexpr uint16_t kFmtBits16           = 1U << 4;
static constexpr uint16_t kFmtBits20           = 2U << 4;
static constexpr uint16_t kFmtBits24           = 3U << 4;
static constexpr uint16_t kFmtBits32           = 4U << 4;
static constexpr uint16_t kFmt48k2ch16b        = 0x0011U;
static constexpr uint16_t kFmt48k2ch32b        = 0x0041U;

// SMMUv2 / ARM MMU-500 global register offsets (matching TegraNvmeCore.h).
static constexpr size_t   kSmmuScr0            = 0x0000U;
static constexpr size_t   kSmmuIdr0            = 0x0020U;
static constexpr size_t   kSmmuGfsr            = 0x0048U;
static constexpr size_t   kSmmuSmrBase         = 0x0800U;
static constexpr size_t   kSmmuS2crBase        = 0x0C00U;
static constexpr uint32_t kSmmuScr0ClientPd    = 1U << 0;
static constexpr uint32_t kSmmuScr0ExidEnable  = 1U << 3;
static constexpr uint32_t kSmmuScr0Usfcfg      = 1U << 10;
static constexpr uint32_t kSmmuIdr0Exids       = 1U << 8;
static constexpr uint32_t kSmmuIdr0Sms         = 1U << 27;
static constexpr uint32_t kSmmuSmrValid        = 1U << 31;
static constexpr uint32_t kSmmuS2crExidValid   = 1U << 10;
static constexpr uint32_t kSmmuS2crTypeMask    = 3U << 16;
static constexpr uint32_t kSmmuS2crTypeTrans   = 0U << 16;
static constexpr uint32_t kSmmuS2crTypeBypass  = 1U << 16;

enum class Status : int32_t {
    Ok           = 0,
    BadArg       = -1,
    Timeout      = -2,
    NoCodec      = -3,
    NoSink       = -4,
    BadEld       = -5,
    NoRoute      = -6,
    BufferFull   = -7,
    Unsupported  = -8,
    IoError      = -9,
};

inline void dmaBarrier() {
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

inline void cacheCleanInv(const void *ptr, size_t bytes) {
#if defined(__aarch64__)
    if (!ptr || bytes == 0U) return;
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t(63U);
    const uintptr_t end = (reinterpret_cast<uintptr_t>(ptr) + bytes + 63U) & ~uintptr_t(63U);
    for (uintptr_t a = start; a < end; a += 64U) {
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
#else
    (void)ptr;
    (void)bytes;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

inline uint32_t readLe32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

inline void writeLe32(uint8_t *p, uint32_t v) {
    p[0] = uint8_t(v);
    p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16);
    p[3] = uint8_t(v >> 24);
}

struct RegIo {
    void *cookie;
    uint8_t  (*read8)(void *cookie, uint32_t off);
    uint16_t (*read16)(void *cookie, uint32_t off);
    uint32_t (*read32)(void *cookie, uint32_t off);
    void     (*write8)(void *cookie, uint32_t off, uint8_t val);
    void     (*write16)(void *cookie, uint32_t off, uint16_t val);
    void     (*write32)(void *cookie, uint32_t off, uint32_t val);
    void     (*delayUs)(void *cookie, uint32_t us);
};

// SMMU-500 stream inspection & bypass (mirrors TegraNvmeCore.h for SID 0x03).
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
    if (smmuExidsActive(idr0, scr0)) return 0xFFFFU;
    const uint32_t bits = (idr0 >> 9) & 0xFU;
    return (bits >= 16U) ? 0xFFFFU : ((1U << bits) - 1U);
}

inline bool smmuSmrMatches(uint32_t idr0, uint32_t scr0, uint32_t smr, uint16_t streamId) {
    const uint32_t sidMask = smmuSidMask(idr0, scr0);
    const uint32_t id = smr & 0xFFFFU;
    const uint32_t mask = (smr >> 16) & (smmuExidsActive(idr0, scr0) ? 0xFFFFU : 0x7FFFU);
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
    rep.numSmrg = rep.idr0 & 0xFFU;
    rep.exids = smmuExidsActive(rep.idr0, rep.scr0) ? 1U : 0U;
    if (rep.scr0 & kSmmuScr0ClientPd) {
        rep.action = SmmuStreamAction::GlobalBypass;
        return rep;
    }
    if (!(rep.idr0 & kSmmuIdr0Sms) || rep.numSmrg == 0U ||
        kSmmuS2crBase + size_t(rep.numSmrg) * 4U > io.registerBytes) {
        return rep;
    }
    if (rep.gfsr != 0U) {
        rep.action = SmmuStreamAction::FaultPending;
        return rep;
    }
    const uint32_t sidMask = smmuSidMask(rep.idr0, rep.scr0);
    if ((uint32_t(streamId) & ~sidMask) != 0U) return rep;

    for (uint32_t slot = 0U; slot < rep.numSmrg; ++slot) {
        uint32_t smr = 0U, s2cr = 0U;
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
            }
            ++rep.matchCount;
        }
    }
    if (rep.matchCount > 1U) {
        rep.action = SmmuStreamAction::ConflictAmbiguous;
    } else if (rep.matchCount == 0U) {
        rep.action = (rep.scr0 & kSmmuScr0Usfcfg) ? SmmuStreamAction::UnmatchedFault
                                                  : SmmuStreamAction::UnmatchedBypass;
    } else {
        const uint32_t type = rep.s2cr & kSmmuS2crTypeMask;
        rep.action = (type == kSmmuS2crTypeBypass) ? SmmuStreamAction::MatchedBypass
                   : (type == kSmmuS2crTypeTrans)  ? SmmuStreamAction::NeedsTranslation
                                                   : SmmuStreamAction::MatchedFault;
    }
    return rep;
}

inline Status configureSmmuStreamBypass(const SmmuIo &io, uint16_t streamId, SmmuStreamReport *out) {
    if (!out || !io.write32 || !io.barrier) return Status::BadArg;
    *out = inspectSmmuStream(io, streamId);
    if (out->action == SmmuStreamAction::GlobalBypass ||
        out->action == SmmuStreamAction::MatchedBypass ||
        out->action == SmmuStreamAction::UnmatchedBypass) {
        return Status::Ok;
    }
    if (out->action != SmmuStreamAction::NeedsTranslation &&
        out->action != SmmuStreamAction::MatchedFault &&
        out->action != SmmuStreamAction::UnmatchedFault) {
        return Status::Unsupported;
    }
    if (out->matchCount == 1U) {
        const uint32_t mask = (out->smr >> 16) & (out->exids ? 0xFFFFU : 0x7FFFU);
        if ((mask & smmuSidMask(out->idr0, out->scr0)) != 0U) return Status::Unsupported;
    }
    const uint32_t slot = (out->matchCount == 1U) ? out->matchedSlot : out->firstFreeSlot;
    if (out->matchCount == 0U && !out->hasFreeSlot) return Status::BufferFull;

    const size_t smrOff = kSmmuSmrBase + size_t(slot) * 4U;
    const size_t s2crOff = kSmmuS2crBase + size_t(slot) * 4U;
    const uint32_t desiredSmr = (out->exids ? 0U : kSmmuSmrValid) | uint32_t(streamId);
    const uint32_t desiredS2cr = kSmmuS2crTypeBypass | (out->exids ? kSmmuS2crExidValid : 0U);

    if (io.write32(io.cookie, s2crOff, kSmmuS2crTypeBypass) || io.barrier(io.cookie) ||
        io.write32(io.cookie, smrOff, desiredSmr) || io.barrier(io.cookie)) {
        return Status::IoError;
    }
    if (out->exids && (io.write32(io.cookie, s2crOff, desiredS2cr) || io.barrier(io.cookie))) {
        return Status::IoError;
    }
    uint32_t rbSmr = 0U, rbS2cr = 0U;
    if (io.read32(io.cookie, smrOff, &rbSmr) || io.read32(io.cookie, s2crOff, &rbS2cr)) {
        return Status::IoError;
    }
    if (rbSmr != desiredSmr || rbS2cr != desiredS2cr) return Status::IoError;
    *out = inspectSmmuStream(io, streamId);
    return (out->action == SmmuStreamAction::MatchedBypass) ? Status::Ok : Status::Unsupported;
}

// Tegra234 IPFS / FPCI / PCI config initialization (hda_tegra.c:hda_tegra_init).
inline Status initTegraIpfs(const RegIo &io) {
    if (!io.read32 || !io.write32) return Status::BadArg;

    uint32_t v = io.read32(io.cookie, kRegIpfsConfig);
    io.write32(io.cookie, kRegIpfsConfig, v | kIpfsEnFpci);

    v = io.read32(io.cookie, kRegCfgCmd);
    v &= ~kCfgCmdDisableIntr;
    v |= kCfgCmdMemSpace | kCfgCmdIoSpace | kCfgCmdBusMaster | kCfgCmdSerr;
    io.write32(io.cookie, kRegCfgCmd, v);

    io.write32(io.cookie, kRegCfgBar0, kCfgBar0InitProgram);
    io.write32(io.cookie, kRegCfgBar0, kCfgBar0FinalProgram);
    io.write32(io.cookie, kRegIpfsFpciBar0, kFpciBar0Start);

    v = io.read32(io.cookie, kRegIpfsIntrMask);
    io.write32(io.cookie, kRegIpfsIntrMask, v | kIpfsEnIntr);
    dmaBarrier();
    return Status::Ok;
}

// Tegra234 GCAP reports ISS=0, yet HW SDO0 lives at stream descriptor index 4 (offset 0x100).
inline uint32_t outputStreamIndex(uint16_t gcap) {
    const uint32_t iss = (uint32_t(gcap) >> 8) & 0xFU;
    return (iss == 0U) ? kTegra234Sdo0Index : iss;
}

inline uint32_t streamRegOffset(uint32_t streamIndex, uint32_t reg) {
    return kHdaBar0Offset + kRegSdBase + streamIndex * kRegSdStride + reg;
}

inline bool encodeHdaFormat(uint32_t sampleRate, uint32_t channels, uint32_t bits, uint16_t *out) {
    if (!out || channels == 0U || channels > 16U) return false;
    uint16_t base = kFmtBase48K;
    uint16_t mult = 0U;
    uint16_t div  = 0U;
    switch (sampleRate) {
        case 48000U: base = kFmtBase48K; mult = 0U; div = 0U; break;
        case 44100U: base = kFmtBase44K; mult = 0U; div = 0U; break;
        case 32000U: base = kFmtBase48K; mult = 1U; div = 2U; break; /* 48 * 2 / 3 */
        case 96000U: base = kFmtBase48K; mult = 1U; div = 0U; break;
        default: return false;
    }
    uint16_t b = 0U;
    switch (bits) {
        case 16U: b = kFmtBits16; break;
        case 20U: b = kFmtBits20; break;
        case 24U: b = kFmtBits24; break;
        case 32U: b = kFmtBits32; break;
        default: return false;
    }
    *out = uint16_t(base | (mult << 11) | (div << 8) | b | uint16_t(channels - 1U));
    return true;
}

inline bool is4BitVerb(uint32_t verb) {
    return verb == 0x200U || verb == 0x300U || verb == 0x400U || verb == 0x500U ||
           verb == 0xA00U || verb == 0xB00U || verb == 0xC00U || verb == 0xD00U;
}

inline bool encodeVerb(uint8_t codecAddr, uint8_t nid, uint32_t verb, uint16_t param, uint32_t *out) {
    if (!out || codecAddr >= 16U || nid >= 128U || verb > 0xFFFU) return false;
    if (is4BitVerb(verb)) {
        *out = (uint32_t(codecAddr) << 28) | (uint32_t(nid) << 20) |
               (verb << 8) | uint32_t(param);
    } else {
        if (param > 0xFFU) return false;
        *out = (uint32_t(codecAddr) << 28) | (uint32_t(nid) << 20) |
               (verb << 8) | uint32_t(param);
    }
    return true;
}

// HDA controller bus state (CORB/RIRB + position buffer + Tegra234 SDO0).
struct HdaBus {
    RegIo    io;
    uint32_t *corb;
    uint32_t *rirb;
    uint64_t corbPhys;
    uint64_t rirbPhys;
    uint64_t posBufPhys;
    uint16_t rirbRp;
    uint16_t gcap;
    uint32_t sdoIndex;
    uint16_t codecMask;
    bool     useInterrupts;
};

inline uint32_t barReg(uint32_t reg) { return kHdaBar0Offset + reg; }

inline Status resetLink(HdaBus &bus, bool fullReset) {
    if (!bus.io.read8 || !bus.io.read16 || !bus.io.read32 ||
        !bus.io.write16 || !bus.io.write32 || !bus.io.delayUs) {
        return Status::BadArg;
    }
    if (fullReset) {
        if (bus.io.read32(bus.io.cookie, barReg(kRegGctl)) & kGctlReset) {
            bus.io.write16(bus.io.cookie, barReg(kRegStateSts), kStateStsMask);
        }
        uint32_t gctl = bus.io.read32(bus.io.cookie, barReg(kRegGctl));
        bus.io.write32(bus.io.cookie, barReg(kRegGctl), gctl & ~kGctlReset);
        bool entered = false;
        for (uint32_t i = 0U; i < 200U; ++i) {
            if ((bus.io.read8(bus.io.cookie, barReg(kRegGctl)) & kGctlReset) == 0U) {
                entered = true;
                break;
            }
            bus.io.delayUs(bus.io.cookie, 500U);
        }
        if (!entered) return Status::Timeout;
        bus.io.delayUs(bus.io.cookie, 500U);

        gctl = bus.io.read32(bus.io.cookie, barReg(kRegGctl));
        bus.io.write32(bus.io.cookie, barReg(kRegGctl), gctl | kGctlReset);
        bool exited = false;
        for (uint32_t i = 0U; i < 200U; ++i) {
            if ((bus.io.read8(bus.io.cookie, barReg(kRegGctl)) & kGctlReset) != 0U) {
                exited = true;
                break;
            }
            bus.io.delayUs(bus.io.cookie, 500U);
        }
        if (!exited) return Status::Timeout;
        bus.io.delayUs(bus.io.cookie, 1000U);
    }
    if ((bus.io.read8(bus.io.cookie, barReg(kRegGctl)) & kGctlReset) == 0U) {
        return Status::Timeout;
    }
    bus.gcap = bus.io.read16(bus.io.cookie, barReg(kRegGcap));
    bus.sdoIndex = outputStreamIndex(bus.gcap);
    bus.codecMask = bus.io.read16(bus.io.cookie, barReg(kRegStateSts));
    return Status::Ok;
}

inline Status initCmdIo(HdaBus &bus) {
    if (!bus.corb || !bus.rirb || bus.corbPhys == 0ULL || bus.rirbPhys == 0ULL) {
        return Status::BadArg;
    }
    if ((bus.gcap & kGcap64Ok) == 0U &&
        ((bus.corbPhys >> 32) != 0ULL || (bus.rirbPhys >> 32) != 0ULL)) {
        return Status::Unsupported;
    }
    // Stop DMA before reprogramming ring base/size.
    bus.io.write8(bus.io.cookie, barReg(kRegCorbCtl), 0U);
    bus.io.write8(bus.io.cookie, barReg(kRegRirbCtl), 0U);

    // Clear pending status.
    bus.io.write16(bus.io.cookie, barReg(kRegStateSts), kStateStsMask);
    bus.io.write8(bus.io.cookie, barReg(kRegRirbSts), kRirbStsMask);
    bus.io.write32(bus.io.cookie, barReg(kRegIntSts), kIntCtrlEn | kIntAllStream);

    // CORB: 256 entries (size encoding 0x02).
    memset(bus.corb, 0, kMaxCorbEntries * 4U);
    cacheCleanInv(bus.corb, kMaxCorbEntries * 4U);
    bus.io.write32(bus.io.cookie, barReg(kRegCorbLBase), uint32_t(bus.corbPhys));
    bus.io.write32(bus.io.cookie, barReg(kRegCorbUBase), uint32_t(bus.corbPhys >> 32));
    bus.io.write8(bus.io.cookie, barReg(kRegCorbSize), 0x02U);
    bus.io.write16(bus.io.cookie, barReg(kRegCorbWp), 0U);
    bus.io.write16(bus.io.cookie, barReg(kRegCorbRp), kCorbRpRst);
    // Tegra234 sets AZX_DCAPS_CORBRP_SELF_CLEAR; still tolerate hardware that latches bit 15.
    for (uint32_t i = 0U; i < 100U; ++i) {
        if ((bus.io.read16(bus.io.cookie, barReg(kRegCorbRp)) & kCorbRpRst) == 0U) break;
        bus.io.delayUs(bus.io.cookie, 10U);
    }
    if ((bus.io.read16(bus.io.cookie, barReg(kRegCorbRp)) & kCorbRpRst) != 0U) {
        bus.io.write16(bus.io.cookie, barReg(kRegCorbRp), 0U);
        for (uint32_t i = 0U; i < 100U; ++i) {
            if (bus.io.read16(bus.io.cookie, barReg(kRegCorbRp)) == 0U) break;
            bus.io.delayUs(bus.io.cookie, 10U);
        }
    }
    bus.io.write8(bus.io.cookie, barReg(kRegCorbCtl), kCorbCtlRun);

    // RIRB: 256 entries x 8 bytes (size encoding 0x02).
    memset(bus.rirb, 0, kMaxRirbEntries * 8U);
    cacheCleanInv(bus.rirb, kMaxRirbEntries * 8U);
    bus.rirbRp = 0U;
    bus.io.write32(bus.io.cookie, barReg(kRegRirbLBase), uint32_t(bus.rirbPhys));
    bus.io.write32(bus.io.cookie, barReg(kRegRirbUBase), uint32_t(bus.rirbPhys >> 32));
    bus.io.write8(bus.io.cookie, barReg(kRegRirbSize), 0x02U);
    bus.io.write16(bus.io.cookie, barReg(kRegRirbWp), kRirbWpRst);
    bus.io.write16(bus.io.cookie, barReg(kRegRintCnt), 1U);
    bus.io.write8(bus.io.cookie, barReg(kRegRirbCtl),
                  bus.useInterrupts ? (kRirbCtlDmaEn | kRirbCtlIrqEn) : kRirbCtlDmaEn);

    // Accept unsolicited responses.
    const uint32_t gctl = bus.io.read32(bus.io.cookie, barReg(kRegGctl));
    bus.io.write32(bus.io.cookie, barReg(kRegGctl), gctl | kGctlUnsol);

    if (bus.posBufPhys != 0ULL) {
        bus.io.write32(bus.io.cookie, barReg(kRegDplBase),
                       uint32_t(bus.posBufPhys) | kDplBaseEnable);
        bus.io.write32(bus.io.cookie, barReg(kRegDpuBase), uint32_t(bus.posBufPhys >> 32));
    }
    dmaBarrier();
    return Status::Ok;
}

inline void stopCmdIo(HdaBus &bus) {
    bus.io.write32(bus.io.cookie, barReg(kRegIntCtl), 0U);
    bus.io.write8(bus.io.cookie, barReg(kRegRirbCtl), 0U);
    bus.io.write8(bus.io.cookie, barReg(kRegCorbCtl), 0U);
    for (uint32_t i = 0U; i < 100U; ++i) {
        if ((bus.io.read8(bus.io.cookie, barReg(kRegRirbCtl)) & kRirbCtlDmaEn) == 0U &&
            (bus.io.read8(bus.io.cookie, barReg(kRegCorbCtl)) & kCorbCtlRun) == 0U) {
            break;
        }
        bus.io.delayUs(bus.io.cookie, 10U);
    }
    const uint32_t gctl = bus.io.read32(bus.io.cookie, barReg(kRegGctl));
    bus.io.write32(bus.io.cookie, barReg(kRegGctl), gctl & ~kGctlUnsol);
    bus.io.write32(bus.io.cookie, barReg(kRegDplBase), 0U);
    bus.io.write32(bus.io.cookie, barReg(kRegDpuBase), 0U);
    dmaBarrier();
}

inline Status sendVerbAndWait(HdaBus &bus, uint8_t codecAddr, uint8_t nid,
                              uint32_t verb, uint16_t param, uint32_t *responseOut) {
    uint32_t cmd = 0U;
    if (!encodeVerb(codecAddr, nid, verb, param, &cmd)) return Status::BadArg;

    uint16_t wp = bus.io.read16(bus.io.cookie, barReg(kRegCorbWp));
    if (wp == 0xFFFFU) return Status::IoError;
    wp = uint16_t((wp + 1U) % kMaxCorbEntries);
    const uint16_t rp = bus.io.read16(bus.io.cookie, barReg(kRegCorbRp)) & 0xFFU;
    if (wp == rp) return Status::BufferFull;

    bus.corb[wp] = cmd;
    cacheCleanInv(&bus.corb[wp], 4U);
    bus.io.write16(bus.io.cookie, barReg(kRegCorbWp), wp);
    dmaBarrier();

    for (uint32_t poll = 0U; poll < 5000U; ++poll) {
        const uint16_t rirbWp = bus.io.read16(bus.io.cookie, barReg(kRegRirbWp)) & 0xFFU;
        if (rirbWp != bus.rirbRp) {
            cacheCleanInv(bus.rirb, kMaxRirbEntries * 8U);
            while (bus.rirbRp != rirbWp) {
                bus.rirbRp = uint16_t((bus.rirbRp + 1U) % kMaxRirbEntries);
                const uint32_t res = bus.rirb[size_t(bus.rirbRp) * 2U];
                const uint32_t resEx = bus.rirb[size_t(bus.rirbRp) * 2U + 1U];
                if ((resEx & kRirbExUnsolEv) != 0U) continue;
                if ((resEx & 0xFU) == codecAddr) {
                    if (responseOut) *responseOut = res;
                    return Status::Ok;
                }
            }
        }
        bus.io.delayUs(bus.io.cookie, 20U);
    }
    return Status::Timeout;
}

inline Status codecRead(HdaBus &bus, uint8_t cad, uint8_t nid, uint32_t verb,
                        uint16_t param, uint32_t *out) {
    return sendVerbAndWait(bus, cad, nid, verb, param, out);
}

inline Status codecWrite(HdaBus &bus, uint8_t cad, uint8_t nid, uint32_t verb, uint16_t param) {
    return sendVerbAndWait(bus, cad, nid, verb, param, nullptr);
}

// CEA-861D ELD parser (sound/pci/hda/hda_eld.c).
struct ParsedEld {
    uint8_t  eldVer;
    uint8_t  connType;     /* 0=HDMI, 1=DP */
    uint8_t  sadCount;
    uint8_t  spkAlloc;
    uint16_t manufactureId;
    uint16_t productId;
    char     monitorName[kEldMaxMnl + 1U];
    bool     hasLpcm48k;
    bool     hasLpcm16b;
    bool     hasLpcm24b;
    uint8_t  maxChannels;
};

inline Status parseEld(const uint8_t *buf, size_t size, ParsedEld *out) {
    if (!buf || !out || size < kEldFixedBytes) return Status::BadEld;
    memset(out, 0, sizeof(*out));
    const uint8_t ver = uint8_t((buf[0] >> 3) & 0x1FU);
    if (ver != kEldVerCea861D && ver != kEldVerPartial) return Status::BadEld;
    const uint8_t mnl = uint8_t(buf[4] & 0x1FU);
    const uint8_t connType = uint8_t((buf[5] >> 2) & 0x03U);
    const uint8_t sadCount = uint8_t((buf[5] >> 4) & 0x0FU);
    if (mnl > kEldMaxMnl || size_t(kEldFixedBytes) + mnl > size) return Status::BadEld;
    if (connType != kConnTypeHdmi && connType != kConnTypeDp) return Status::BadEld;

    out->eldVer = ver;
    out->connType = connType;
    out->sadCount = sadCount;
    out->spkAlloc = uint8_t(buf[7] & 0x7FU);
    out->manufactureId = uint16_t(uint16_t(buf[16]) | (uint16_t(buf[17]) << 8));
    out->productId = uint16_t(uint16_t(buf[18]) | (uint16_t(buf[19]) << 8));
    memcpy(out->monitorName, buf + kEldFixedBytes, mnl);
    out->monitorName[mnl] = '\0';

    // All CEA-861 audio sinks must support basic audio (2ch 48 kHz 16-bit LPCM).
    out->maxChannels = 2U;
    for (uint8_t i = 0U; i < sadCount; ++i) {
        const size_t off = size_t(kEldFixedBytes) + mnl + size_t(i) * 3U;
        if (off + 3U > size) return Status::BadEld;
        const uint8_t fmt = uint8_t((buf[off] >> 3) & 0x0FU);
        const uint8_t ch = uint8_t((buf[off] & 0x07U) + 1U);
        const uint8_t rates = buf[off + 1];
        const uint8_t bits = buf[off + 2];
        if (fmt == kCeaFmtLpcm) {
            if ((rates & (1U << 2)) != 0U) { /* bit 2 = 48 kHz */
                out->hasLpcm48k = true;
            }
            if ((bits & (1U << 0)) != 0U) out->hasLpcm16b = true;
            if ((bits & (1U << 2)) != 0U) out->hasLpcm24b = true;
            if (ch > out->maxChannels) out->maxChannels = ch;
        }
    }
    if (sadCount == 0U) {
        out->hasLpcm48k = true;
        out->hasLpcm16b = true;
    }
    return Status::Ok;
}

struct HdmiRoute {
    uint8_t   codecAddr;
    uint32_t  vendorId;
    uint8_t   afgNid;
    uint8_t   cvtNid;
    uint8_t   pinNid;
    uint8_t   devId;
    uint8_t   muxIndex;
    uint8_t   connCount;
    bool      dpMst;
    bool      pinHasOutAmp;
    bool      sinkPresent;
    bool      eldValid;
    uint8_t   connType; /* 0=HDMI, 1=DP */
    ParsedEld eld;
};

inline Status readPinConnections(HdaBus &bus, uint8_t cad, uint8_t pinNid,
                                 uint8_t *outList, uint8_t maxLen, uint8_t *outCount) {
    if (!outList || !outCount) return Status::BadArg;
    *outCount = 0U;
    uint32_t parm = 0U;
    Status st = codecRead(bus, cad, pinNid, kVerbParameters, kParConnListLen, &parm);
    if (st != Status::Ok) return st;
    const bool isLong = (parm & 0x80U) != 0U;
    const uint8_t len = uint8_t(parm & 0x7FU);
    uint8_t count = 0U;
    const uint8_t step = isLong ? 2U : 4U;
    for (uint8_t idx = 0U; idx < len && count < maxLen; idx = uint8_t(idx + step)) {
        uint32_t val = 0U;
        st = codecRead(bus, cad, pinNid, kVerbGetConnectList, idx, &val);
        if (st != Status::Ok) return st;
        for (uint8_t j = 0U; j < step && uint8_t(idx + j) < len && count < maxLen; ++j) {
            const uint32_t shift = isLong ? (uint32_t(j) * 16U) : (uint32_t(j) * 8U);
            const uint32_t mask = isLong ? 0xFFFFU : 0xFFU;
            const uint32_t entry = (val >> shift) & mask;
            if ((isLong && (entry & 0x8000U)) || (!isLong && (entry & 0x80U))) {
                continue; /* range end marker */
            }
            outList[count++] = uint8_t(entry & 0x7FU);
        }
    }
    *outCount = count;
    return Status::Ok;
}

inline Status readPinEld(HdaBus &bus, uint8_t cad, uint8_t pinNid,
                         uint8_t *buf, size_t cap, size_t *outSize) {
    if (!buf || !outSize || cap < kEldFixedBytes) return Status::BadArg;
    *outSize = 0U;
    uint32_t sizeResp = 0U;
    Status st = codecRead(bus, cad, pinNid, kVerbGetHdmiDipSize, kDipSizeEldBuf, &sizeResp);
    if (st != Status::Ok) return st;
    uint32_t size = sizeResp & 0xFFU;
    if (size == 0U) size = kEldMaxSize;
    if (size < kEldFixedBytes || size > kEldMaxSize || size > cap) return Status::BadEld;
    for (uint32_t i = 0U; i < size; ++i) {
        uint32_t data = 0U;
        st = codecRead(bus, cad, pinNid, kVerbGetHdmiEldd, uint16_t(i), &data);
        if (st != Status::Ok || (data & kElddValid) == 0U) return Status::BadEld;
        const uint8_t byte = uint8_t(data & 0xFFU);
        if (i == 0U && byte == 0U) return Status::BadEld;
        buf[i] = byte;
    }
    *outSize = size;
    return Status::Ok;
}

struct PinDiag {
    uint8_t  pinNid;
    uint8_t  devId;
    uint8_t  connType; /* 0=HDMI, 1=DP, 0xff=unknown */
    uint8_t  eldValid;
    uint32_t pinSense;
    uint32_t cfgDef;
};

struct CodecDiag {
    uint8_t  codecAddr;
    uint32_t vendorId;
    uint8_t  afgNid;
    uint8_t  numCvts;
    uint8_t  numPins;
    uint8_t  pinEntries;
    uint8_t  skippedPortNone;
    PinDiag  pins[16];
};

inline Status discoverHdmiCodec(HdaBus &bus, bool forcePin, HdmiRoute *out, CodecDiag *diag = nullptr) {
    if (!out) return Status::BadArg;
    memset(out, 0, sizeof(*out));
    out->connType = 0xFFU;
    if (diag) memset(diag, 0, sizeof(*diag));
    if (bus.codecMask == 0U) return Status::NoCodec;

    bool foundAnyCodec = false;
    HdmiRoute fallback = {};
    bool haveFallback = false;

    for (uint8_t cad = 0U; cad < kMaxCodecs; ++cad) {
        if ((bus.codecMask & (1U << cad)) == 0U) continue;
        foundAnyCodec = true;

        uint32_t vendorId = 0U;
        if (codecRead(bus, cad, 0U, kVerbParameters, kParVendorId, &vendorId) != Status::Ok) {
            continue;
        }
        if (diag && diag->vendorId == 0U) {
            diag->codecAddr = cad;
            diag->vendorId = vendorId;
        }
        uint32_t fgCount = 0U;
        if (codecRead(bus, cad, 0U, kVerbParameters, kParNodeCount, &fgCount) != Status::Ok) {
            continue;
        }
        const uint8_t fgStart = uint8_t((fgCount >> 16) & 0xFFU);
        const uint8_t fgTotal = uint8_t(fgCount & 0xFFU);
        uint8_t afgNid = 0U;
        for (uint8_t f = 0U; f < fgTotal; ++f) {
            uint32_t ftype = 0U;
            const uint8_t nid = uint8_t(fgStart + f);
            if (codecRead(bus, cad, nid, kVerbParameters, kParFunctionType, &ftype) == Status::Ok &&
                (ftype & 0xFFU) == kGrpAudioFunction) {
                afgNid = nid;
                break;
            }
        }
        if (afgNid == 0U) continue;
        if (diag && diag->afgNid == 0U) diag->afgNid = afgNid;

        uint32_t subCount = 0U;
        if (codecRead(bus, cad, afgNid, kVerbParameters, kParNodeCount, &subCount) != Status::Ok) {
            continue;
        }
        const uint8_t startNid = uint8_t((subCount >> 16) & 0xFFU);
        const uint8_t totalNodes = uint8_t(subCount & 0xFFU);

        uint8_t cvts[16] = {};
        uint8_t numCvts = 0U;
        uint8_t pins[16] = {};
        uint32_t pinWcaps[16] = {};
        uint32_t pinCfgs[16] = {};
        uint8_t numPins = 0U;

        for (uint8_t i = 0U; i < totalNodes; ++i) {
            const uint8_t nid = uint8_t(startNid + i);
            uint32_t wcaps = 0U;
            if (codecRead(bus, cad, nid, kVerbParameters, kParAudioWidgetCap, &wcaps) != Status::Ok) {
                continue;
            }
            if ((wcaps & kWcapDigital) == 0U) continue;
            const uint32_t wtype = (wcaps & kWcapTypeMask) >> kWcapTypeShift;
            if (wtype == kWidAudOut && numCvts < 16U) {
                cvts[numCvts++] = nid;
            } else if (wtype == kWidPin && numPins < 16U) {
                uint32_t pcaps = 0U, cfgDef = 0U;
                if (codecRead(bus, cad, nid, kVerbParameters, kParPinCap, &pcaps) != Status::Ok) {
                    continue;
                }
                if ((pcaps & (kPinCapHdmi | kPinCapDp)) == 0U) continue;
                if (codecRead(bus, cad, nid, kVerbGetConfigDef, 0U, &cfgDef) == Status::Ok) {
                    const uint32_t portConn = (cfgDef >> 30) & 0x3U;
                    if (portConn == kJackPortNone && !forcePin) {
                        if (diag) ++diag->skippedPortNone;
                        continue;
                    }
                }
                pins[numPins] = nid;
                pinWcaps[numPins] = wcaps;
                pinCfgs[numPins] = cfgDef;
                ++numPins;
            }
        }
        if (diag && diag->codecAddr == cad) {
            diag->numCvts = numCvts;
            diag->numPins = numPins;
        }
        if (numCvts == 0U || numPins == 0U) continue;

        // Tegra234 HDMI/DP codec (0x10de0031+) uses DP MST device entries.
        const bool dpMst = (vendorId == 0x10DE0031U) || ((vendorId >> 16) == 0x10DEU && (vendorId & 0xFFFFU) >= 0x0031U);

        for (uint8_t p = 0U; p < numPins; ++p) {
            const uint8_t pinNid = pins[p];
            if ((pinWcaps[p] & kWcapConnList) == 0U) continue;
            uint8_t devCount = 1U;
            if (dpMst) {
                uint32_t devLen = 0U;
                if (codecRead(bus, cad, pinNid, kVerbParameters, kParDevListLen, &devLen) == Status::Ok) {
                    devCount = uint8_t((devLen & kDevListLenMask) + 1U);
                    if (devCount > 8U) devCount = 8U;
                }
            }
            for (uint8_t d = 0U; d < devCount; ++d) {
                if (dpMst && devCount > 1U) {
                    (void)codecWrite(bus, cad, pinNid, kVerbSetDeviceSel, d);
                }
                uint8_t conns[16] = {};
                uint8_t connCount = 0U;
                if (readPinConnections(bus, cad, pinNid, conns, 16U, &connCount) != Status::Ok ||
                    connCount == 0U) {
                    continue;
                }
                uint8_t chosenCvt = 0U, muxIndex = 0U;
                bool matchedCvt = false;
                for (uint8_t ci = 0U; ci < connCount && !matchedCvt; ++ci) {
                    for (uint8_t vi = 0U; vi < numCvts; ++vi) {
                        if (conns[ci] == cvts[vi]) {
                            chosenCvt = cvts[vi];
                            muxIndex = ci;
                            matchedCvt = true;
                            break;
                        }
                    }
                }
                if (!matchedCvt) continue;

                uint32_t sense = 0U;
                const bool senseOk = (codecRead(bus, cad, pinNid, kVerbGetPinSense, 0U, &sense) == Status::Ok);
                const bool present = senseOk && ((sense & kPinSensePresence) != 0U);
                const bool eldv = senseOk && ((sense & kPinSenseEldv) != 0U);

                HdmiRoute cand = {};
                cand.codecAddr = cad;
                cand.vendorId = vendorId;
                cand.afgNid = afgNid;
                cand.cvtNid = chosenCvt;
                cand.pinNid = pinNid;
                cand.devId = d;
                cand.muxIndex = muxIndex;
                cand.connCount = connCount;
                cand.dpMst = dpMst;
                cand.pinHasOutAmp = (pinWcaps[p] & kWcapOutAmp) != 0U;
                cand.sinkPresent = present;

                if (present && eldv) {
                    uint8_t eldBuf[kEldMaxSize] = {};
                    size_t eldSize = 0U;
                    if (readPinEld(bus, cad, pinNid, eldBuf, sizeof(eldBuf), &eldSize) == Status::Ok &&
                        parseEld(eldBuf, eldSize, &cand.eld) == Status::Ok) {
                        cand.eldValid = true;
                        cand.connType = cand.eld.connType;
                        if (cand.eld.hasLpcm48k) {
                            *out = cand;
                            return Status::Ok;
                        }
                    }
                }
                if (diag && diag->pinEntries < 16U) {
                    PinDiag &pd = diag->pins[diag->pinEntries++];
                    pd.pinNid = pinNid;
                    pd.devId = d;
                    pd.connType = cand.eldValid ? cand.connType : 0xFFU;
                    pd.eldValid = cand.eldValid ? 1U : 0U;
                    pd.pinSense = sense;
                    pd.cfgDef = pinCfgs[p];
                }
                if (!haveFallback && (present || forcePin)) {
                    cand.connType = kConnTypeDp;
                    fallback = cand;
                    haveFallback = true;
                }
            }
        }
    }

    if (haveFallback) {
        *out = fallback;
        return Status::Ok;
    }
    return foundAnyCodec ? Status::NoSink : Status::NoCodec;
}

// Build 9-byte Audio InfoFrame DIP (HDMI vs Nvidia DP workaround in patch_hdmi.c).
inline void buildAudioInfoframe(uint8_t connType, uint8_t channels, uint8_t out[9]) {
    memset(out, 0, 9U);
    const uint8_t cc = (channels > 0U) ? uint8_t(channels - 1U) : 1U;
    if (connType == kConnTypeDp) {
        /* Nvidia DisplayPort workaround: HDMI layout with DP header bytes. */
        out[0] = 0x84U;
        out[1] = 0x1BU;
        out[2] = uint8_t(0x11U << 2); /* 0x44 */
    } else {
        out[0] = 0x84U;
        out[1] = 0x01U;
        out[2] = 0x0AU;
    }
    out[4] = cc; /* CC0..2 */
    uint8_t sum = 0U;
    for (size_t i = 0U; i < 9U; ++i) sum = uint8_t(sum + out[i]);
    out[3] = uint8_t(0U - sum);
}

// Tegra234 scratch0 format notification + verb 0xF80 host interrupt trigger.
inline Status tegra234SetFormat(HdaBus &bus, const HdmiRoute &route, uint16_t format) {
    const uint8_t targetNid = route.dpMst ? route.cvtNid : route.afgNid;
    uint32_t prev = 0U;
    Status st = codecRead(bus, route.codecAddr, targetNid, kNvGetScratch0, 0U, &prev);
    if (st != Status::Ok) return st;
    uint8_t b3 = uint8_t((prev >> 24) & 0xFFU);
    if (format == 0U) {
        b3 = uint8_t(b3 & ~kNvScratchValid);
    } else {
        b3 = uint8_t(b3 | kNvScratchValid);
    }
    if ((st = codecWrite(bus, route.codecAddr, targetNid, kNvSetScratch0Byte0, uint8_t(format & 0xFFU))) != Status::Ok ||
        (st = codecWrite(bus, route.codecAddr, targetNid, kNvSetScratch0Byte1, uint8_t(format >> 8))) != Status::Ok ||
        (st = codecWrite(bus, route.codecAddr, targetNid, kNvSetScratch0Byte2, 0U)) != Status::Ok ||
        (st = codecWrite(bus, route.codecAddr, targetNid, kNvSetScratch0Byte3, b3)) != Status::Ok ||
        (st = codecWrite(bus, route.codecAddr, targetNid, kNvSetHostIntr, 0x01U)) != Status::Ok) {
        return st;
    }
    return Status::Ok;
}

inline Status configurePlaybackRoute(HdaBus &bus, const HdmiRoute &route,
                                     uint8_t streamTag, uint16_t format) {
    if (streamTag == 0U || streamTag > 15U) return Status::BadArg;
    Status st = codecWrite(bus, route.codecAddr, route.afgNid, kVerbSetPowerState, 0U);
    if (st != Status::Ok) return st;
    (void)codecWrite(bus, route.codecAddr, route.cvtNid, kVerbSetPowerState, 0U);
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetPowerState, 0U);
    (void)codecWrite(bus, route.codecAddr, route.cvtNid, kVerbSetDigiConv1, kDig1Enable);

    if (route.dpMst) {
        (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetDeviceSel, route.devId);
    }
    if (route.connCount > 1U) {
        (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetConnectSel, route.muxIndex);
    }
    (void)codecWrite(bus, route.codecAddr, route.cvtNid, kVerbSetCvtChanCount, 1U); /* 2 channels */
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetHdmiChanSlot, (0U << 4) | 0U);
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetHdmiChanSlot, (1U << 4) | 1U);

    uint8_t dip[9] = {};
    buildAudioInfoframe(route.connType == 0xFFU ? kConnTypeDp : route.connType, 2U, dip);
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetHdmiDipIdx, 0U);
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetHdmiDipXmit, kDipXmitDisable);
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetHdmiDipIdx, 0U);
    for (size_t i = 0U; i < sizeof(dip); ++i) {
        (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetHdmiDipData, dip[i]);
    }
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetHdmiDipIdx, 0U);
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetHdmiDipXmit, kDipXmitBest);

    if (route.pinHasOutAmp) {
        (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetAmpGainMute, kAmpOutUnmute);
    }
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetPinCtrl, kPinCtlOutEn);
    if ((st = codecWrite(bus, route.codecAddr, route.cvtNid, kVerbSetStreamFormat, format)) != Status::Ok) {
        return st;
    }
    if ((st = codecWrite(bus, route.codecAddr, route.cvtNid, kVerbSetChanStreamId,
                         uint16_t(streamTag << 4))) != Status::Ok) {
        return st;
    }
    if (route.dpMst) {
        (void)tegra234SetFormat(bus, route, format);
    }
    return Status::Ok;
}

inline void teardownPlaybackRoute(HdaBus &bus, const HdmiRoute &route) {
    if (route.dpMst) {
        (void)tegra234SetFormat(bus, route, 0U);
        (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetDeviceSel, route.devId);
    }
    (void)codecWrite(bus, route.codecAddr, route.cvtNid, kVerbSetChanStreamId, 0U);
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetPinCtrl, 0U);
    (void)codecWrite(bus, route.codecAddr, route.pinNid, kVerbSetHdmiDipXmit, kDipXmitDisable);
}

// BDL descriptor builder honoring AZX_DCAPS_4K_BDLE_BOUNDARY.
struct DmaSegment {
    uint64_t phys;
    uint32_t bytes;
};

struct BdlEntry {
    uint32_t addrLo;
    uint32_t addrHi;
    uint32_t length;
    uint32_t flags;
};
static_assert(sizeof(BdlEntry) == 16, "HDA BDL entry must be 16 bytes");

inline Status buildBdl4K(const DmaSegment *segs, size_t segCount, bool allow64Bit,
                         uint32_t maxChunkBytes, bool iocPerEntry,
                         uint8_t *bdlOut, size_t maxEntries,
                         uint32_t *outEntryCount, uint32_t *outTotalBytes) {
    if (!segs || segCount == 0U || !bdlOut || maxEntries == 0U || !outEntryCount || !outTotalBytes) {
        return Status::BadArg;
    }
    if (maxChunkBytes == 0U) maxChunkBytes = kBdlAlign4K;
    uint32_t count = 0U;
    uint32_t total = 0U;
    for (size_t i = 0U; i < segCount; ++i) {
        uint64_t pa = segs[i].phys;
        uint32_t rem = segs[i].bytes;
        if (pa == 0ULL || rem == 0U || (pa & 0x7FULL) != 0ULL) return Status::BadArg;
        if (!allow64Bit && ((pa + rem - 1ULL) >> 32) != 0ULL) return Status::Unsupported;
        while (rem > 0U) {
            if (count >= maxEntries || count >= kMaxBdlEntries) return Status::BufferFull;
            const uint32_t pageRem = kBdlAlign4K - uint32_t(pa & (kBdlAlign4K - 1U));
            uint32_t chunk = rem;
            if (chunk > pageRem) chunk = pageRem;
            if (chunk > maxChunkBytes) chunk = maxChunkBytes;
            uint8_t *slot = bdlOut + size_t(count) * sizeof(BdlEntry);
            writeLe32(slot + 0, uint32_t(pa));
            writeLe32(slot + 4, uint32_t(pa >> 32));
            writeLe32(slot + 8, chunk);
            writeLe32(slot + 12, iocPerEntry ? kBdlFlagIoc : 0U);
            pa += chunk;
            rem -= chunk;
            total += chunk;
            ++count;
        }
    }
    if (count > 0U && !iocPerEntry) {
        writeLe32(bdlOut + size_t(count - 1U) * sizeof(BdlEntry) + 12, kBdlFlagIoc);
    }
    if (total == 0U || (total & 0x7FU) != 0U) return Status::BadArg;
    *outEntryCount = count;
    *outTotalBytes = total;
    return Status::Ok;
}

inline Status resetOutputStream(HdaBus &bus) {
    const uint32_t sdo = bus.sdoIndex;
    const uint32_t ctlOff = streamRegOffset(sdo, kSdCtl);
    const uint32_t stsOff = streamRegOffset(sdo, kSdSts);

    const uint8_t ctl0 = bus.io.read8(bus.io.cookie, ctlOff);
    const bool wasRunning = (ctl0 & kSdCtlRun) != 0U;
    bus.io.write8(bus.io.cookie, ctlOff, uint8_t(ctl0 & ~(kSdCtlRun | kSdIntMask)));
    bus.io.write8(bus.io.cookie, stsOff, kSdIntMask);

    bus.io.write8(bus.io.cookie, ctlOff, uint8_t(kSdCtlReset));
    bool entered = false;
    for (uint32_t i = 0U; i < 100U; ++i) {
        if ((bus.io.read8(bus.io.cookie, ctlOff) & kSdCtlReset) != 0U) {
            entered = true;
            break;
        }
        bus.io.delayUs(bus.io.cookie, 3U);
    }
    if (!entered) return Status::Timeout;
    if (wasRunning) bus.io.delayUs(bus.io.cookie, kTegraDmaStopDelayUs);

    bus.io.write8(bus.io.cookie, ctlOff, 0U);
    for (uint32_t i = 0U; i < 100U; ++i) {
        if ((bus.io.read8(bus.io.cookie, ctlOff) & kSdCtlReset) == 0U) {
            return Status::Ok;
        }
        bus.io.delayUs(bus.io.cookie, 3U);
    }
    return Status::Timeout;
}

inline Status setupOutputStream(HdaBus &bus, uint8_t streamTag, uint16_t format,
                                uint64_t bdlPhys, uint32_t bdlEntries, uint32_t cblBytes) {
    if (streamTag == 0U || streamTag > 15U || bdlPhys == 0ULL || bdlEntries < 2U ||
        bdlEntries > kMaxBdlEntries || cblBytes == 0U || (cblBytes & 0x7FU) != 0U) {
        return Status::BadArg;
    }
    if ((bus.gcap & kGcap64Ok) == 0U && (bdlPhys >> 32) != 0ULL) return Status::Unsupported;
    const Status rst = resetOutputStream(bus);
    if (rst != Status::Ok) return rst;

    const uint32_t sdo = bus.sdoIndex;
    uint32_t ctl = bus.io.read32(bus.io.cookie, streamRegOffset(sdo, kSdCtl));
    ctl = (ctl & ~kSdCtlTagMask) | (uint32_t(streamTag) << kSdCtlTagShift);
    bus.io.write32(bus.io.cookie, streamRegOffset(sdo, kSdCtl), ctl);
    bus.io.write32(bus.io.cookie, streamRegOffset(sdo, kSdCbl), cblBytes);
    bus.io.write16(bus.io.cookie, streamRegOffset(sdo, kSdFormat), format);
    bus.io.write16(bus.io.cookie, streamRegOffset(sdo, kSdLvi), uint16_t(bdlEntries - 1U));
    bus.io.write32(bus.io.cookie, streamRegOffset(sdo, kSdBdlPl), uint32_t(bdlPhys));
    bus.io.write32(bus.io.cookie, streamRegOffset(sdo, kSdBdlPu), uint32_t(bdlPhys >> 32));
    dmaBarrier();
    return Status::Ok;
}

inline void startOutputStream(HdaBus &bus) {
    const uint32_t sdo = bus.sdoIndex;
    const uint32_t intCtl = bus.io.read32(bus.io.cookie, barReg(kRegIntCtl));
    if (bus.useInterrupts) {
        bus.io.write32(bus.io.cookie, barReg(kRegIntCtl),
                       intCtl | kIntGlobalEn | kIntCtrlEn | (1U << sdo));
    }
    const uint32_t ctlOff = streamRegOffset(sdo, kSdCtl);
    const uint8_t ctl = bus.io.read8(bus.io.cookie, ctlOff);
    bus.io.write8(bus.io.cookie, streamRegOffset(sdo, kSdSts), kSdIntMask);
    bus.io.write8(bus.io.cookie, ctlOff,
                  uint8_t(ctl | kSdCtlRun | (bus.useInterrupts ? kSdIntMask : 0U)));
    dmaBarrier();
}

inline void stopOutputStream(HdaBus &bus) {
    const uint32_t sdo = bus.sdoIndex;
    const uint32_t ctlOff = streamRegOffset(sdo, kSdCtl);
    const uint8_t ctl = bus.io.read8(bus.io.cookie, ctlOff);
    bus.io.write8(bus.io.cookie, ctlOff, uint8_t(ctl & ~(kSdCtlRun | kSdIntMask)));
    bus.io.write8(bus.io.cookie, streamRegOffset(sdo, kSdSts), kSdIntMask);
    const uint32_t intCtl = bus.io.read32(bus.io.cookie, barReg(kRegIntCtl));
    bus.io.write32(bus.io.cookie, barReg(kRegIntCtl), intCtl & ~(1U << sdo));
    dmaBarrier();
}

// Ring buffer & LPIB math helpers (host-testable, zero FP, zero __udivti3).
inline uint64_t q32TicksPerFrame(uint64_t freqHz, uint32_t rate) {
    if (rate == 0U) return 0ULL;
    const uint64_t q = freqHz / uint64_t(rate);
    uint64_t r = freqHz % uint64_t(rate);
    uint64_t frac = 0ULL;
    for (int i = 0; i < 32; ++i) {
        r <<= 1;
        frac <<= 1;
        if (r >= uint64_t(rate)) {
            r -= uint64_t(rate);
            frac |= 1ULL;
        }
    }
    return (q << 32) | frac;
}

inline uint32_t lpibAdvanceBytes(uint32_t prevLpib, uint32_t curLpib, uint32_t cblBytes) {
    if (cblBytes == 0U) return 0U;
    prevLpib %= cblBytes;
    curLpib %= cblBytes;
    return (curLpib >= prevLpib) ? (curLpib - prevLpib) : (cblBytes - prevLpib + curLpib);
}

// Plan the next DMA ring refill safely. If the pump thread wakes late and HW
// LPIB has overtaken writeCursorBytes (ahead > cblBytes / 2), snap back to a
// frame-aligned offset just ahead of LPIB instead of stalling for ~300 ms.
inline bool planDmaRefill(uint32_t lpib, uint32_t writeCursorBytes, uint32_t cblBytes,
                          uint32_t targetAheadBytes, uint32_t maxFrames,
                          uint32_t *outStartCursorBytes, uint32_t *outFrames,
                          bool *outOverrun) {
    if (!outStartCursorBytes || !outFrames || !outOverrun ||
        cblBytes < ORIN_AUDIO_FRAME_BYTES || (cblBytes % ORIN_AUDIO_FRAME_BYTES) != 0U ||
        maxFrames == 0U) {
        return false;
    }
    const uint32_t halfCbl = cblBytes / 2U;
    if (targetAheadBytes > halfCbl) targetAheadBytes = halfCbl;
    lpib %= cblBytes;
    writeCursorBytes %= cblBytes;

    const uint32_t aheadBytes = lpibAdvanceBytes(lpib, writeCursorBytes, cblBytes);
    if (aheadBytes > halfCbl) {
        uint32_t snap = (lpib + ORIN_AUDIO_FRAME_BYTES - 1U) & ~(ORIN_AUDIO_FRAME_BYTES - 1U);
        snap %= cblBytes;
        uint32_t frames = targetAheadBytes / ORIN_AUDIO_FRAME_BYTES;
        if (frames > maxFrames) frames = maxFrames;
        *outStartCursorBytes = snap;
        *outFrames = frames;
        *outOverrun = true;
        return true;
    }
    *outStartCursorBytes = writeCursorBytes;
    *outOverrun = false;
    if (aheadBytes >= targetAheadBytes) {
        *outFrames = 0U;
        return true;
    }
    uint32_t frames = (targetAheadBytes - aheadBytes) / ORIN_AUDIO_FRAME_BYTES;
    if (frames > maxFrames) frames = maxFrames;
    *outFrames = frames;
    return true;
}

inline uint32_t copyAndClearRingFrames(int16_t *ring, uint32_t ringFrames,
                                       uint64_t startFrame, int16_t *dstDma,
                                       uint32_t dmaByteOff, uint32_t cblBytes,
                                       uint32_t frames, bool muted) {
    if (!ring || !dstDma || ringFrames == 0U || cblBytes < ORIN_AUDIO_FRAME_BYTES ||
        (cblBytes % ORIN_AUDIO_FRAME_BYTES) != 0U) {
        return 0U;
    }
    const uint32_t dmaFrames = cblBytes / ORIN_AUDIO_FRAME_BYTES;
    uint32_t dstFrame = (dmaByteOff / ORIN_AUDIO_FRAME_BYTES) % dmaFrames;
    for (uint32_t i = 0U; i < frames; ++i) {
        const uint32_t ridx = uint32_t((startFrame + i) % ringFrames);
        const int16_t l = ring[size_t(ridx) * 2U];
        const int16_t r = ring[size_t(ridx) * 2U + 1U];
        ring[size_t(ridx) * 2U] = 0;
        ring[size_t(ridx) * 2U + 1U] = 0;
        dstDma[size_t(dstFrame) * 2U] = muted ? 0 : l;
        dstDma[size_t(dstFrame) * 2U + 1U] = muted ? 0 : r;
        dstFrame = (dstFrame + 1U) % dmaFrames;
    }
    return frames;
}

} // namespace orin_hda
#endif /* __cplusplus */
