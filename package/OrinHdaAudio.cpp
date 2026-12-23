// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tegra234 HDA DisplayPort/HDMI Audio driver (IOService + IOUserClient) for
// Jetson AGX Orin 64G (macos-27.3-26C5035r), gated by boot-arg audio=1.
//
// Boot-args:
//   audio=1           Enable OrinHdaAudio driver probe (default 0 = off).
//   audio-force-pin=1 Allow routing even if monitor reports no valid ELD.
//   audio-bpmp=0      Skip BPMP clock/reset checks (default 1 = check/enable).
//
// Strictly zero STL, exceptions, RTTI, floating point, or weak imports.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <string.h>

#include "OrinHdaAudio.h"
#include "TegraBpmp.h"

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void orin_hda_audio_static_init(void) __asm__("__GLOBAL__sub_I_OrinHdaAudio.cpp");
extern "C" IOReturn armcpu_spi_attach(
    uint32_t intid,
    bool edge,
    void (*handler)(void *),
    void *context,
    uint32_t *readback,
    uint64_t *router);

extern "C" {
volatile int32_t orin_hda_stage = 0;
volatile int32_t orin_hda_status = 0;
volatile uint32_t orin_hda_irqs = 0;
}

namespace {

using namespace orin_hda;

#define HDA_LOG(fmt, ...) do { \
    kprintf(fmt, ##__VA_ARGS__); \
    IOLog(fmt, ##__VA_ARGS__); \
} while (0)

constexpr uint64_t kHdaDmaMask40 = 0x000000FFFFFFC000ULL;
constexpr uint32_t kPumpSleepMs  = 5U;

struct HdaDriverState {
    IOLock *lock = nullptr;
    IOMemoryMap *hdaMap = nullptr;
    IOMemoryMap *smmuMap = nullptr;
    IOMemoryMap *hspMap = nullptr;
    IOMemoryMap *bpmpTxMap = nullptr;
    IOMemoryMap *bpmpRxMap = nullptr;

    volatile uint8_t *hdaRegs = nullptr;
    volatile uint8_t *smmuRegs = nullptr;
    size_t smmuBytes = 0U;

    IOBufferMemoryDescriptor *ctrlDesc = nullptr;
    IOBufferMemoryDescriptor *ringDesc = nullptr;
    IOBufferMemoryDescriptor *hwCtrlDesc = nullptr;
    IOBufferMemoryDescriptor *pcmDmaDesc = nullptr;

    OrinAudioControl *ctrl = nullptr;
    int16_t *ring = nullptr;
    uint8_t *hwCtrlCpu = nullptr;
    uint64_t hwCtrlPhys = 0ULL;
    int16_t *pcmDmaCpu = nullptr;
    uint64_t pcmDmaPhys = 0ULL;
    uint32_t bdlEntries = 0U;
    uint32_t cblBytes = 0U;

    HdaBus bus = {};
    HdmiRoute route = {};
    tegra_bpmp_t bpmp = {};

    bool hwReady = false;
    bool sinkReady = false;
    bool running = false;
    bool pumpActive = false;
    bool pumpStop = false;
    uint32_t clientsRunning = 0U;
    uint32_t lastLpib = 0U;
    uint32_t writeCursorBytes = 0U;
    uint64_t playFrame = 0ULL;
    uint64_t anchorHost = 0ULL;
    uint64_t ticksPerFrameQ32 = 0ULL;
    thread_t pumpThread = THREAD_NULL;
};

HdaDriverState gHda;

void delayUsCb(void *, uint32_t us) { IODelay(us); }

uint8_t hdaRead8(void *c, uint32_t off) {
    auto *st = static_cast<HdaDriverState *>(c);
    if (!st->hdaRegs || off >= kHdaMmioSize) return 0xFFU;
    return *reinterpret_cast<volatile uint8_t *>(st->hdaRegs + off);
}

uint16_t hdaRead16(void *c, uint32_t off) {
    auto *st = static_cast<HdaDriverState *>(c);
    if (!st->hdaRegs || off > kHdaMmioSize - 2U) return 0xFFFFU;
    return *reinterpret_cast<volatile uint16_t *>(st->hdaRegs + off);
}

uint32_t hdaRead32(void *c, uint32_t off) {
    auto *st = static_cast<HdaDriverState *>(c);
    if (!st->hdaRegs || off > kHdaMmioSize - 4U) return 0xFFFFFFFFU;
    return *reinterpret_cast<volatile uint32_t *>(st->hdaRegs + off);
}

void hdaWrite8(void *c, uint32_t off, uint8_t v) {
    auto *st = static_cast<HdaDriverState *>(c);
    if (!st->hdaRegs || off >= kHdaMmioSize) return;
    *reinterpret_cast<volatile uint8_t *>(st->hdaRegs + off) = v;
}

void hdaWrite16(void *c, uint32_t off, uint16_t v) {
    auto *st = static_cast<HdaDriverState *>(c);
    if (!st->hdaRegs || off > kHdaMmioSize - 2U) return;
    *reinterpret_cast<volatile uint16_t *>(st->hdaRegs + off) = v;
}

void hdaWrite32(void *c, uint32_t off, uint32_t v) {
    auto *st = static_cast<HdaDriverState *>(c);
    if (!st->hdaRegs || off > kHdaMmioSize - 4U) return;
    *reinterpret_cast<volatile uint32_t *>(st->hdaRegs + off) = v;
}

int smmuRead32(void *c, size_t off, uint32_t *out) {
    auto *st = static_cast<HdaDriverState *>(c);
    if (!st->smmuRegs || !out || off > st->smmuBytes - 4U) return -1;
    *out = *reinterpret_cast<volatile uint32_t *>(st->smmuRegs + off);
    return 0;
}

int smmuWrite32(void *c, size_t off, uint32_t v) {
    auto *st = static_cast<HdaDriverState *>(c);
    if (!st->smmuRegs || off > st->smmuBytes - 4U) return -1;
    *reinterpret_cast<volatile uint32_t *>(st->smmuRegs + off) = v;
    return 0;
}

int smmuBarrier(void *) {
    dmaBarrier();
    return 0;
}

IOMemoryMap *mapPhys(uint64_t phys, size_t size) {
    IODeviceMemory *mem = IODeviceMemory::withRange(
        static_cast<IOPhysicalAddress>(phys), static_cast<IOByteCount>(size));
    if (!mem) return nullptr;
    IOMemoryMap *map = mem->map(kIOMapInhibitCache);
    mem->release();
    return map;
}

void hdaIsr(void *ctx) {
    auto *st = static_cast<HdaDriverState *>(ctx);
    if (!st || !st->hdaRegs) return;
    const uint32_t intSts = hdaRead32(st, barReg(kRegIntSts));
    if (intSts == 0U || intSts == 0xFFFFFFFFU) return;

    __atomic_fetch_add(&orin_hda_irqs, 1U, __ATOMIC_RELAXED);
    if (st->ctrl) {
        __atomic_fetch_add(&st->ctrl->out_irqs, 1U, __ATOMIC_RELAXED);
    }
    if ((intSts & kIntCtrlEn) != 0U) {
        const uint8_t rSts = hdaRead8(st, barReg(kRegRirbSts));
        if (rSts != 0U) {
            hdaWrite8(st, barReg(kRegRirbSts), uint8_t(rSts & kRirbStsMask));
        }
    }
    if (st->hwReady && (intSts & (1U << st->bus.sdoIndex)) != 0U) {
        hdaWrite8(st, streamRegOffset(st->bus.sdoIndex, kSdSts), kSdIntMask);
    }
    dmaBarrier();
}

void releaseHwDma() {
    if (gHda.pcmDmaDesc) {
        gHda.pcmDmaDesc->complete(kIODirectionInOut);
        OSSafeReleaseNULL(gHda.pcmDmaDesc);
    }
    if (gHda.hwCtrlDesc) {
        gHda.hwCtrlDesc->complete(kIODirectionInOut);
        OSSafeReleaseNULL(gHda.hwCtrlDesc);
    }
    gHda.pcmDmaCpu = nullptr;
    gHda.pcmDmaPhys = 0ULL;
    gHda.hwCtrlCpu = nullptr;
    gHda.hwCtrlPhys = 0ULL;
}

void teardownHdaHardware() {
    if (gHda.running && gHda.hwReady) {
        stopOutputStream(gHda.bus);
        gHda.running = false;
    }
    if (gHda.sinkReady && gHda.hwReady) {
        teardownPlaybackRoute(gHda.bus, gHda.route);
        gHda.sinkReady = false;
    }
    if (gHda.hwReady) {
        stopCmdIo(gHda.bus);
        gHda.hwReady = false;
    }
    releaseHwDma();
}

bool ensureBpmpClocks() {
    unsigned wantBpmp = 1U;
    PE_parse_boot_argn("audio-bpmp", &wantBpmp, sizeof(wantBpmp));
    if (wantBpmp == 0U) {
        HDA_LOG("OrinHdaAudio: BPMP skipped (audio-bpmp=0)\n");
        return true;
    }

    gHda.hspMap = mapPhys(TEGRA234_HSP_TOP0_PHYS, TEGRA234_HSP_TOP0_SIZE);
    gHda.bpmpTxMap = mapPhys(TEGRA234_BPMP_SHMEM_TX_PHYS, TEGRA234_BPMP_SHMEM_TX_SIZE);
    gHda.bpmpRxMap = mapPhys(TEGRA234_BPMP_SHMEM_RX_PHYS, TEGRA234_BPMP_SHMEM_RX_SIZE);
    if (!gHda.hspMap || !gHda.bpmpTxMap || !gHda.bpmpRxMap) {
        HDA_LOG("OrinHdaAudio: BPMP MMIO map failed\n");
        return false;
    }
    auto *hsp = reinterpret_cast<volatile uint8_t *>(gHda.hspMap->getVirtualAddress());
    auto *tx = reinterpret_cast<volatile uint8_t *>(gHda.bpmpTxMap->getVirtualAddress());
    auto *rx = reinterpret_cast<volatile uint8_t *>(gHda.bpmpRxMap->getVirtualAddress());
    if (tegra_bpmp_init(&gHda.bpmp, hsp, TEGRA234_HSP_TOP0_SIZE, tx, rx, delayUsCb, nullptr) != 0) {
        HDA_LOG("OrinHdaAudio: tegra_bpmp_init failed\n");
        return false;
    }

    // Reuse channel 3 if NvidiaXnuProbe already established it; only sync on failure.
    const uint32_t txSt = *reinterpret_cast<volatile uint32_t *>(gHda.bpmp.tx_queue + 4U);
    if (txSt == TEGRA_IVC_STATE_ESTABLISHED) {
        gHda.bpmp.synced = 1U;
    }
    uint32_t reply = 0U;
    if (tegra_bpmp_ping(&gHda.bpmp, 0x00484441U, &reply) != 0) {
        if (tegra_bpmp_channel_sync(&gHda.bpmp, 500000U) != 0 ||
            tegra_bpmp_ping(&gHda.bpmp, 0x00484441U, &reply) != 0) {
            HDA_LOG("OrinHdaAudio: BPMP ping failed\n");
            return false;
        }
    }

    // Never power-cycle DISP; UEFI DisplayPort scanout owns it.
    uint32_t pdState = 0U;
    if (tegra_bpmp_pg_get_state(&gHda.bpmp, kPdDisp, &pdState) == 0 && pdState == BPMP_PG_STATE_OFF) {
        if (tegra_bpmp_pg_set_state(&gHda.bpmp, kPdDisp, BPMP_PG_STATE_ON) != 0) {
            HDA_LOG("OrinHdaAudio: BPMP DISP power-on failed\n");
            return false;
        }
    }

    const int rcClk1 = tegra_bpmp_clk_enable(&gHda.bpmp, kClkAzaBit);
    const int rcClk2 = tegra_bpmp_clk_enable(&gHda.bpmp, kClkAza2xBit);
    int64_t rateBit = 0, rate2x = 0;
    (void)tegra_bpmp_clk_get_rate(&gHda.bpmp, kClkAzaBit, &rateBit);
    (void)tegra_bpmp_clk_get_rate(&gHda.bpmp, kClkAza2xBit, &rate2x);
    const int rcRst1 = tegra_bpmp_reset_deassert(&gHda.bpmp, kResetHda);
    const int rcRst2 = tegra_bpmp_reset_deassert(&gHda.bpmp, kResetHdaCodec);
    IODelay(100);

    HDA_LOG("OrinHdaAudio: BPMP disp=%u clk(bit=%d/%lldHz 2x=%d/%lldHz) rst(hda=%d codec=%d)\n",
            pdState, rcClk1, static_cast<long long>(rateBit),
            rcClk2, static_cast<long long>(rate2x), rcRst1, rcRst2);
    return (rcClk1 == 0 && rcClk2 == 0 && rcRst1 == 0 && rcRst2 == 0);
}

bool ensureSmmuBypass() {
    gHda.smmuMap = mapPhys(kSmmuNiso0Base, kSmmuMapBytes);
    if (!gHda.smmuMap || !gHda.smmuMap->getVirtualAddress()) {
        HDA_LOG("OrinHdaAudio: SMMU-500 map failed\n");
        return false;
    }
    gHda.smmuRegs = reinterpret_cast<volatile uint8_t *>(gHda.smmuMap->getVirtualAddress());
    gHda.smmuBytes = gHda.smmuMap->getLength();
    SmmuIo io = {&gHda, gHda.smmuBytes, smmuRead32, smmuWrite32, smmuBarrier};
    SmmuStreamReport rep = {};
    const Status st = configureSmmuStreamBypass(io, kHdaStreamId, &rep);
    HDA_LOG("OrinHdaAudio: SMMU-500 0x%llx sid=0x%x action=%u status=%d SMR=0x%x S2CR=0x%x\n",
            static_cast<unsigned long long>(kSmmuNiso0Base), kHdaStreamId,
            static_cast<unsigned>(rep.action), static_cast<int>(st), rep.smr, rep.s2cr);
    return st == Status::Ok;
}

bool allocContigDma(size_t bytes, IOBufferMemoryDescriptor **outDesc,
                    uint8_t **outCpu, uint64_t *outPhys) {
    const IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                              static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                              static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
    IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        opts,
        static_cast<mach_vm_size_t>(bytes),
        kHdaDmaMask40);
    if (!desc) return false;
    if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
        desc->release();
        return false;
    }
    void *cpu = desc->getBytesNoCopy();
    IOByteCount segLen = 0U;
    const uint64_t phys = static_cast<uint64_t>(
        desc->getPhysicalSegment(0U, &segLen, kIOMemoryMapperNone));
    if (!cpu || phys == 0ULL || segLen < bytes || (phys & 0x3FFFULL) != 0ULL) {
        desc->complete(kIODirectionInOut);
        desc->release();
        return false;
    }
    memset(cpu, 0, bytes);
    cacheCleanInv(cpu, bytes);
    *outDesc = desc;
    *outCpu = static_cast<uint8_t *>(cpu);
    *outPhys = phys;
    return true;
}

bool allocSharedBuffers() {
    const IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                              static_cast<IOOptionBits>(kIOMemoryKernelUserShared);
    gHda.ctrlDesc = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, opts, ORIN_AUDIO_CTRL_BYTES, PAGE_SIZE);
    gHda.ringDesc = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task, opts, ORIN_AUDIO_RING_BYTES, PAGE_SIZE);
    if (!gHda.ctrlDesc || !gHda.ringDesc) {
        OSSafeReleaseNULL(gHda.ctrlDesc);
        OSSafeReleaseNULL(gHda.ringDesc);
        return false;
    }
    gHda.ctrl = static_cast<OrinAudioControl *>(gHda.ctrlDesc->getBytesNoCopy());
    gHda.ring = static_cast<int16_t *>(gHda.ringDesc->getBytesNoCopy());
    if (!gHda.ctrl || !gHda.ring) {
        OSSafeReleaseNULL(gHda.ctrlDesc);
        OSSafeReleaseNULL(gHda.ringDesc);
        gHda.ctrl = nullptr;
        gHda.ring = nullptr;
        return false;
    }
    memset(gHda.ctrl, 0, ORIN_AUDIO_CTRL_BYTES);
    memset(gHda.ring, 0, ORIN_AUDIO_RING_BYTES);

    mach_timebase_info_data_t tb = {};
    clock_timebase_info(&tb);
    const uint64_t freqHz = tb.numer ? (1000000000ULL * tb.denom / tb.numer) : 24000000ULL;
    gHda.ticksPerFrameQ32 = q32TicksPerFrame(freqHz, ORIN_AUDIO_RATE);
    gHda.anchorHost = mach_absolute_time();

    gHda.ctrl->magic = ORIN_AUDIO_MAGIC;
    gHda.ctrl->version = ORIN_AUDIO_VERSION;
    gHda.ctrl->rate = ORIN_AUDIO_RATE;
    gHda.ctrl->channels = ORIN_AUDIO_CHANNELS;
    gHda.ctrl->sample_bits = ORIN_AUDIO_SAMPLE_BITS;
    gHda.ctrl->period_frames = ORIN_AUDIO_PERIOD_FRAMES;
    gHda.ctrl->ring_frames = ORIN_AUDIO_RING_FRAMES;
    gHda.ctrl->lead_frames = ORIN_AUDIO_LEAD_FRAMES;
    gHda.ctrl->zero_period_frames = ORIN_AUDIO_RING_FRAMES;
    gHda.ctrl->latency_frames = ORIN_AUDIO_LATENCY_FRAMES;
    gHda.ctrl->ticks_per_frame_q32 = gHda.ticksPerFrameQ32;
    gHda.ctrl->out_anchor_host = gHda.anchorHost;
    return true;
}

Status initHdaHardware() {
    if (!ensureBpmpClocks()) return Status::IoError;
    if (!ensureSmmuBypass()) return Status::Unsupported;

    gHda.hdaMap = mapPhys(kHdaMmioBase, kHdaMmioSize);
    if (!gHda.hdaMap || !gHda.hdaMap->getVirtualAddress()) return Status::IoError;
    gHda.hdaRegs = reinterpret_cast<volatile uint8_t *>(gHda.hdaMap->getVirtualAddress());

    uint8_t *pcmCpu = nullptr;
    if (!allocContigDma(kCtrlDmaBytes, &gHda.hwCtrlDesc, &gHda.hwCtrlCpu, &gHda.hwCtrlPhys) ||
        !allocContigDma(ORIN_AUDIO_RING_BYTES, &gHda.pcmDmaDesc, &pcmCpu, &gHda.pcmDmaPhys)) {
        releaseHwDma();
        return Status::IoError;
    }
    gHda.pcmDmaCpu = reinterpret_cast<int16_t *>(pcmCpu);

    gHda.bus = {};
    gHda.bus.io = {&gHda, hdaRead8, hdaRead16, hdaRead32, hdaWrite8, hdaWrite16, hdaWrite32, delayUsCb};
    gHda.bus.corb = reinterpret_cast<uint32_t *>(gHda.hwCtrlCpu + kCorbOffset);
    gHda.bus.rirb = reinterpret_cast<uint32_t *>(gHda.hwCtrlCpu + kRirbOffset);
    gHda.bus.corbPhys = gHda.hwCtrlPhys + kCorbOffset;
    gHda.bus.rirbPhys = gHda.hwCtrlPhys + kRirbOffset;
    gHda.bus.posBufPhys = gHda.hwCtrlPhys + kPosBufOffset;

    uint32_t rb = 0U;
    uint64_t router = 0ULL;
    const IOReturn irqRc = armcpu_spi_attach(kHdaIntid, false, hdaIsr, &gHda, &rb, &router);
    gHda.bus.useInterrupts = (irqRc == kIOReturnSuccess);
    HDA_LOG("OrinHdaAudio: SPI %u (INTID %u) attach rc=0x%x\n", kHdaSpi, kHdaIntid, irqRc);

    Status st = initTegraIpfs(gHda.bus.io);
    if (st != Status::Ok) {
        teardownHdaHardware();
        return st;
    }
    st = resetLink(gHda.bus, true);
    if (st != Status::Ok) {
        HDA_LOG("OrinHdaAudio: resetLink failed (%d)\n", static_cast<int>(st));
        teardownHdaHardware();
        return st;
    }
    st = initCmdIo(gHda.bus);
    if (st != Status::Ok) {
        HDA_LOG("OrinHdaAudio: initCmdIo failed (%d)\n", static_cast<int>(st));
        teardownHdaHardware();
        return st;
    }
    gHda.hwReady = true;
    HDA_LOG("OrinHdaAudio: GCAP=0x%04x sdoIndex=%u codecMask=0x%04x\n",
            gHda.bus.gcap, gHda.bus.sdoIndex, gHda.bus.codecMask);

    unsigned forcePin = 0U;
    PE_parse_boot_argn("audio-force-pin", &forcePin, sizeof(forcePin));
    CodecDiag cdiag = {};
    st = discoverHdmiCodec(gHda.bus, forcePin == 1U, &gHda.route, &cdiag);
    if (st != Status::Ok) {
        HDA_LOG("OrinHdaAudio: no HDMI/DP audio sink (%d), safe teardown -> silent fallback\n",
                static_cast<int>(st));
        HDA_LOG("OrinHdaAudio: codec diag cad=%u vid=0x%08x afg=0x%x cvts=%u pins=%u skipped_none=%u entries=%u\n",
                cdiag.codecAddr, cdiag.vendorId, cdiag.afgNid,
                cdiag.numCvts, cdiag.numPins, cdiag.skippedPortNone, cdiag.pinEntries);
        for (uint8_t i = 0U; i < cdiag.pinEntries; ++i) {
            const PinDiag &pd = cdiag.pins[i];
            HDA_LOG("OrinHdaAudio:   pin=0x%x dev=%u type=%u sense=0x%08x eld=%u cfg=0x%08x\n",
                    pd.pinNid, pd.devId, pd.connType, pd.pinSense, pd.eldValid, pd.cfgDef);
        }
        teardownHdaHardware();
        return st;
    }

    const DmaSegment seg = {gHda.pcmDmaPhys, ORIN_AUDIO_RING_BYTES};
    st = buildBdl4K(&seg, 1U, (gHda.bus.gcap & kGcap64Ok) != 0U, kBdlAlign4K, true,
                    gHda.hwCtrlCpu + kBdlOffset, kMaxBdlEntries,
                    &gHda.bdlEntries, &gHda.cblBytes);
    if (st != Status::Ok) {
        HDA_LOG("OrinHdaAudio: buildBdl4K failed (%d)\n", static_cast<int>(st));
        teardownHdaHardware();
        return st;
    }
    cacheCleanInv(gHda.hwCtrlCpu + kBdlOffset, size_t(gHda.bdlEntries) * sizeof(BdlEntry));

    st = setupOutputStream(gHda.bus, kDefaultStreamTag, kFmt48k2ch16b,
                           gHda.hwCtrlPhys + kBdlOffset, gHda.bdlEntries, gHda.cblBytes);
    if (st != Status::Ok) {
        HDA_LOG("OrinHdaAudio: setupOutputStream failed (%d)\n", static_cast<int>(st));
        teardownHdaHardware();
        return st;
    }
    st = configurePlaybackRoute(gHda.bus, gHda.route, kDefaultStreamTag, kFmt48k2ch16b);
    if (st != Status::Ok) {
        HDA_LOG("OrinHdaAudio: configurePlaybackRoute failed (%d)\n", static_cast<int>(st));
        teardownHdaHardware();
        return st;
    }

    gHda.sinkReady = true;
    if (gHda.ctrl) {
        gHda.ctrl->codec_addr = gHda.route.codecAddr;
        gHda.ctrl->codec_vendor_id = gHda.route.vendorId;
        gHda.ctrl->cvt_nid = gHda.route.cvtNid;
        gHda.ctrl->pin_nid = gHda.route.pinNid;
        gHda.ctrl->pin_dev_id = gHda.route.devId;
        gHda.ctrl->conn_type = gHda.route.connType;
        __atomic_or_fetch(&gHda.ctrl->state,
                          OrinAudioStateHwReady | OrinAudioStateSinkReady,
                          __ATOMIC_RELEASE);
    }
    HDA_LOG("OrinHdaAudio: ready cad=%u vid=0x%08x afg=0x%x cvt=0x%x pin=0x%x dev=%u type=%u eld=%u mon='%s' bdl=%u cbl=%u\n",
            gHda.route.codecAddr, gHda.route.vendorId, gHda.route.afgNid,
            gHda.route.cvtNid, gHda.route.pinNid, gHda.route.devId,
            gHda.route.connType, gHda.route.eldValid ? 1U : 0U,
            gHda.route.eld.monitorName, gHda.bdlEntries, gHda.cblBytes);
    return Status::Ok;
}

uint64_t hostTicksToFrame(uint64_t host) {
    if (!gHda.ticksPerFrameQ32 || host <= gHda.anchorHost) return 0ULL;
    const uint64_t delta = host - gHda.anchorHost;
    // Approximate safely without 128-bit division: delta * 48000 / freqHz via q32.
    const uint64_t ticksPerFrameInt = gHda.ticksPerFrameQ32 >> 32;
    return ticksPerFrameInt ? (delta / ticksPerFrameInt) : 0ULL;
}

void pumpThreadMain(void *, wait_result_t) {
    for (;;) {
        IOLockLock(gHda.lock);
        if (gHda.pumpStop) {
            gHda.pumpActive = false;
            IOLockUnlock(gHda.lock);
            break;
        }
        const bool active = gHda.running;
        if (active && gHda.ctrl && gHda.ring) {
            const uint64_t nowFrame = hostTicksToFrame(mach_absolute_time());
            if (gHda.sinkReady && gHda.pcmDmaCpu && gHda.cblBytes > 0U) {
                const uint32_t lpib = hdaRead32(&gHda, streamRegOffset(gHda.bus.sdoIndex, kSdLpib));
                gHda.ctrl->hw_lpib = lpib;
                gHda.lastLpib = lpib;
                const uint32_t targetAhead = ORIN_AUDIO_PERIOD_FRAMES * 2U * ORIN_AUDIO_FRAME_BYTES;
                uint32_t startCursor = gHda.writeCursorBytes;
                uint32_t take = 0U;
                bool overrun = false;
                if (planDmaRefill(lpib, gHda.writeCursorBytes, gHda.cblBytes, targetAhead,
                                  ORIN_AUDIO_RING_FRAMES, &startCursor, &take, &overrun) &&
                    take > 0U) {
                    const uint64_t written = __atomic_load_n(&gHda.ctrl->out_written, __ATOMIC_ACQUIRE);
                    const bool muted = (__atomic_load_n(&gHda.ctrl->state, __ATOMIC_ACQUIRE) &
                                        OrinAudioStateOutputMuted) != 0U;
                    const uint64_t avail = (written > gHda.playFrame) ? (written - gHda.playFrame) : 0ULL;
                    if (overrun || (written > 0ULL && avail < take)) {
                        __atomic_fetch_add(&gHda.ctrl->out_underruns, 1U, __ATOMIC_RELAXED);
                    }
                    gHda.writeCursorBytes = startCursor;
                    copyAndClearRingFrames(gHda.ring, ORIN_AUDIO_RING_FRAMES, gHda.playFrame,
                                           gHda.pcmDmaCpu, gHda.writeCursorBytes, gHda.cblBytes,
                                           take, muted);
                    const uint32_t bytesCopied = take * ORIN_AUDIO_FRAME_BYTES;
                    if (gHda.writeCursorBytes + bytesCopied <= gHda.cblBytes) {
                        cacheCleanInv(reinterpret_cast<uint8_t *>(gHda.pcmDmaCpu) + gHda.writeCursorBytes,
                                      bytesCopied);
                    } else {
                        const uint32_t first = gHda.cblBytes - gHda.writeCursorBytes;
                        cacheCleanInv(reinterpret_cast<uint8_t *>(gHda.pcmDmaCpu) + gHda.writeCursorBytes, first);
                        cacheCleanInv(gHda.pcmDmaCpu, bytesCopied - first);
                    }
                    gHda.writeCursorBytes = (gHda.writeCursorBytes + bytesCopied) % gHda.cblBytes;
                    gHda.playFrame += take;
                    __atomic_store_n(&gHda.ctrl->out_consumed, gHda.playFrame, __ATOMIC_RELEASE);
                    __atomic_store_n(&gHda.ctrl->out_frames, gHda.playFrame, __ATOMIC_RELEASE);
                }
            } else {
                // Silent fallback: drain & clear ring on host-clock timeline.
                if (nowFrame > gHda.playFrame) {
                    uint64_t delta = nowFrame - gHda.playFrame;
                    if (delta > ORIN_AUDIO_RING_FRAMES) delta = ORIN_AUDIO_RING_FRAMES;
                    for (uint64_t i = 0ULL; i < delta; ++i) {
                        const uint32_t idx = uint32_t((gHda.playFrame + i) % ORIN_AUDIO_RING_FRAMES);
                        gHda.ring[size_t(idx) * 2U] = 0;
                        gHda.ring[size_t(idx) * 2U + 1U] = 0;
                    }
                    gHda.playFrame += delta;
                    __atomic_store_n(&gHda.ctrl->out_consumed, gHda.playFrame, __ATOMIC_RELEASE);
                    __atomic_store_n(&gHda.ctrl->out_frames, gHda.playFrame, __ATOMIC_RELEASE);
                }
            }
        }
        IOLockUnlock(gHda.lock);
        IOSleep(kPumpSleepMs);
    }
    thread_terminate(current_thread());
}

void startOutputLocked() {
    if (gHda.running) return;
    gHda.anchorHost = mach_absolute_time();
    if (gHda.ctrl) {
        const uint32_t seq = gHda.ctrl->out_seq;
        __atomic_store_n(&gHda.ctrl->out_seq, seq | 1U, __ATOMIC_RELEASE);
        gHda.ctrl->out_anchor_host = gHda.anchorHost;
        gHda.ctrl->out_written = 0ULL;
        gHda.ctrl->out_consumed = 0ULL;
        __atomic_store_n(&gHda.ctrl->out_seq, (seq | 1U) + 1U, __ATOMIC_RELEASE);
        __atomic_or_fetch(&gHda.ctrl->state, OrinAudioStateOutputRunning, __ATOMIC_RELEASE);
    }
    gHda.playFrame = 0ULL;
    gHda.lastLpib = 0U;
    gHda.writeCursorBytes = 0U;
    if (gHda.ring) memset(gHda.ring, 0, ORIN_AUDIO_RING_BYTES);
    if (gHda.sinkReady && gHda.pcmDmaCpu && gHda.cblBytes > 0U) {
        memset(gHda.pcmDmaCpu, 0, gHda.cblBytes);
        cacheCleanInv(gHda.pcmDmaCpu, gHda.cblBytes);
        // Reset stream descriptor so stop/start cycles (e.g. consecutive afplay runs)
        // always restart with HW LPIB=0 instead of a stale offset.
        const Status rstSt = setupOutputStream(
            gHda.bus, kDefaultStreamTag, kFmt48k2ch16b,
            gHda.hwCtrlPhys + kBdlOffset, gHda.bdlEntries, gHda.cblBytes);
        const uint32_t targetAhead = ORIN_AUDIO_PERIOD_FRAMES * 2U * ORIN_AUDIO_FRAME_BYTES;
        if (rstSt == Status::Ok) {
            gHda.lastLpib = 0U;
            gHda.writeCursorBytes = targetAhead % gHda.cblBytes;
        } else {
            const uint32_t curLpib = hdaRead32(&gHda, streamRegOffset(gHda.bus.sdoIndex, kSdLpib)) % gHda.cblBytes;
            const uint32_t aligned = (curLpib + ORIN_AUDIO_FRAME_BYTES - 1U) & ~(ORIN_AUDIO_FRAME_BYTES - 1U);
            gHda.lastLpib = curLpib;
            gHda.writeCursorBytes = (aligned + targetAhead) % gHda.cblBytes;
            HDA_LOG("OrinHdaAudio: stream reset fallback (%d), anchor lpib=%u cursor=%u\n",
                    static_cast<int>(rstSt), curLpib, gHda.writeCursorBytes);
        }
        startOutputStream(gHda.bus);
    }
    gHda.running = true;
    if (!gHda.pumpActive) {
        gHda.pumpStop = false;
        gHda.pumpActive = true;
        if (kernel_thread_start(pumpThreadMain, nullptr, &gHda.pumpThread) == KERN_SUCCESS &&
            gHda.pumpThread != THREAD_NULL) {
            thread_deallocate(gHda.pumpThread);
            gHda.pumpThread = THREAD_NULL;
        } else {
            gHda.pumpActive = false;
        }
    }
}

void stopOutputLocked() {
    if (!gHda.running) return;
    gHda.running = false;
    if (gHda.sinkReady) {
        stopOutputStream(gHda.bus);
    }
    if (gHda.ctrl) {
        __atomic_and_fetch(&gHda.ctrl->state, ~static_cast<uint32_t>(OrinAudioStateOutputRunning), __ATOMIC_RELEASE);
    }
}

} // namespace

class OrinHdaAudio : public IOService {
    OSDeclareDefaultStructors(OrinHdaAudio)
public:
    bool start(IOService *provider) override {
        if (!IOService::start(provider)) return false;
        setProperty("NativeSandboxGrantProcess",
                    "coreaudiod,com.apple.audio.Core-Audio-Driver-Service.helper");
        setProperty("IOUserClientClass", ORIN_AUDIO_USERCLIENT_CLASS);
        registerService();
        return true;
    }

    void stop(IOService *provider) override {
        if (gHda.lock) {
            IOLockLock(gHda.lock);
            stopOutputLocked();
            gHda.pumpStop = true;
            teardownHdaHardware();
            IOLockUnlock(gHda.lock);
        }
        IOService::stop(provider);
    }

    IOReturn handleRequest(bool &clientRunning, uint32_t selector) {
        if (!gHda.lock) return kIOReturnNotReady;
        IOLockLock(gHda.lock);
        IOReturn ret = kIOReturnSuccess;
        if (selector == OrinAudioStartOutput) {
            if (!clientRunning) {
                clientRunning = true;
                if (++gHda.clientsRunning == 1U) startOutputLocked();
            }
        } else if (selector == OrinAudioStopOutput) {
            if (clientRunning) {
                clientRunning = false;
                if (gHda.clientsRunning > 0U && --gHda.clientsRunning == 0U) stopOutputLocked();
            }
        } else if (selector != OrinAudioGetStatus) {
            ret = kIOReturnBadArgument;
        }
        IOLockUnlock(gHda.lock);
        return ret;
    }

    void handleClose(bool &clientRunning) {
        if (!gHda.lock) return;
        IOLockLock(gHda.lock);
        if (clientRunning) {
            clientRunning = false;
            if (gHda.clientsRunning > 0U && --gHda.clientsRunning == 0U) stopOutputLocked();
        }
        IOLockUnlock(gHda.lock);
    }
};

OSDefineMetaClassAndStructors(OrinHdaAudio, IOService)

class OrinHdaAudioUserClient : public IOUserClient {
    OSDeclareDefaultStructors(OrinHdaAudioUserClient)
    OrinHdaAudio *owner = nullptr;
    bool clientRunning = false;
public:
    bool start(IOService *provider) override {
        owner = OSDynamicCast(OrinHdaAudio, provider);
        if (!owner || !IOUserClient::start(provider)) {
            owner = nullptr;
            return false;
        }
        return true;
    }

    IOReturn clientClose() override {
        if (owner) owner->handleClose(clientRunning);
        terminate();
        return kIOReturnSuccess;
    }

    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
                                 IOMemoryDescriptor **memory) override {
        if (!options || !memory) return kIOReturnBadArgument;
        IOBufferMemoryDescriptor *desc = nullptr;
        if (type == OrinAudioMemoryControl) desc = gHda.ctrlDesc;
        else if (type == OrinAudioMemoryOutput) desc = gHda.ringDesc;
        else return kIOReturnBadArgument;
        if (!desc) return kIOReturnNotReady;
        desc->retain();
        *options = 0;
        *memory = desc;
        return kIOReturnSuccess;
    }

    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                            IOExternalMethodDispatch *, OSObject *, void *) override {
        if (!owner || !args) return kIOReturnBadArgument;
        if (args->scalarInputCount != 0U || args->structureInputSize != 0U) {
            return kIOReturnBadArgument;
        }
        if (selector == OrinAudioGetStatus && args->scalarOutputCount >= 1U && args->scalarOutput) {
            args->scalarOutput[0] = gHda.ctrl ? static_cast<uint64_t>(gHda.ctrl->state) : 0ULL;
            return kIOReturnSuccess;
        }
        return owner->handleRequest(clientRunning, selector);
    }
};

OSDefineMetaClassAndStructors(OrinHdaAudioUserClient, IOUserClient)

extern "C" void orin_hda_audio_probe(void) {
    unsigned enabled = 0U;
    if (!PE_parse_boot_argn("audio", &enabled, sizeof(enabled)) || enabled != 1U) return;
    if (__atomic_load_n(&orin_hda_stage, __ATOMIC_ACQUIRE) != 0) return;

    __atomic_store_n(&orin_hda_stage, 1, __ATOMIC_RELEASE);
    gHda.lock = IOLockAlloc();
    if (!gHda.lock || !allocSharedBuffers()) {
        orin_hda_status = static_cast<int32_t>(Status::IoError);
        HDA_LOG("OrinHdaAudio: shared buffer alloc failed\n");
        return;
    }

    const Status hwSt = initHdaHardware();
    orin_hda_status = static_cast<int32_t>(hwSt);
    if (gHda.ctrl) gHda.ctrl->last_status = static_cast<int32_t>(hwSt);
    __atomic_store_n(&orin_hda_stage, 2, __ATOMIC_RELEASE);

    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        teardownHdaHardware();
        return;
    }
    orin_hda_audio_static_init();
    if (OSMetaClass::postModLoad(handle) != 0) {
        teardownHdaHardware();
        return;
    }

    OrinHdaAudio *svc = OSTypeAlloc(OrinHdaAudio);
    IOService *parent = IOService::getPlatform();
    if (!svc || !parent || !svc->init() || !svc->attach(parent) || !svc->start(parent)) {
        if (svc) {
            if (parent) svc->detach(parent);
            svc->release();
        }
        teardownHdaHardware();
        return;
    }
    svc->release(); /* platform attachment retains svc */
    __atomic_store_n(&orin_hda_stage, 3, __ATOMIC_RELEASE);
    HDA_LOG("OrinHdaAudio: service published (hw_status=%d sink=%u)\n",
            static_cast<int>(hwSt), gHda.sinkReady ? 1U : 0U);
}
