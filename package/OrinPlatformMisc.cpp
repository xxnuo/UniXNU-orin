// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tegra234 RTC wall-clock, CPU DVFS telemetry/boost, and BPMP thermal + PWM3 fan
// control for Jetson AGX Orin 64G (macos-27.3-26C5035r).
//
// Boot-args (all optional; defaults fit within the 980 B boot-arg budget):
//   rtc=<0|1>        Wall-clock sync from UEFI rtc-epoch or rtc@0c2a0000 (default 1).
//   cpu-boost=<0|1>  Raise cluster NDIV to BPMP max if inherited < 1.8 GHz (default 1).
//   fan=<0|1>        Thermal-reactive PWM3 cooling fan loop (default 1).
#include "OrinPlatformMisc.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>

#include "TegraBpmp.h"

extern "C" void clock_set_calendar_microtime(clock_sec_t secs, clock_usec_t microsecs);

namespace {

#define MISC_LOG(fmt, ...)                  \
    do {                                    \
        kprintf(fmt, ##__VA_ARGS__);        \
        IOLog(fmt, ##__VA_ARGS__);          \
    } while (0)

struct BpmpThermalGetTempReq {
    uint32_t type;
    uint32_t zone;
} __attribute__((packed));

struct BpmpThermalGetTempResp {
    int32_t temp_mc;
} __attribute__((packed));

struct BpmpCpuNdivLimitsReq {
    uint32_t cluster_id;
} __attribute__((packed));

struct BpmpCpuNdivLimitsResp {
    uint32_t ref_clk_hz;
    uint16_t pdiv;
    uint16_t mdiv;
    uint16_t ndiv_max;
    uint16_t ndiv_min;
} __attribute__((packed));

volatile int gStarted = 0;

bool bootArgEnabled(const char *name) {
    unsigned val = 1u;
    if (PE_parse_boot_argn(name, &val, sizeof(val))) {
        return val != 0u;
    }
    return true;
}

static inline uint32_t mmioRead32(volatile uint8_t *base, uint32_t offset) {
    uint32_t val = *reinterpret_cast<volatile uint32_t *>(base + offset);
    __asm__ volatile("dmb sy" ::: "memory");
    return val;
}

static inline void mmioWrite32(volatile uint8_t *base, uint32_t offset, uint32_t val) {
    *reinterpret_cast<volatile uint32_t *>(base + offset) = val;
    __asm__ volatile("dmb sy" ::: "memory");
}

static inline uint64_t mmioRead64(volatile uint8_t *base, uint32_t offset) {
    uint64_t val = *reinterpret_cast<volatile uint64_t *>(base + offset);
    __asm__ volatile("dmb sy" ::: "memory");
    return val;
}

void delayUsCb(void *, uint32_t us) { IODelay(us); }

IOMemoryMap *mapPhys(uint64_t phys, size_t size) {
    IODeviceMemory *mem = IODeviceMemory::withRange(
        static_cast<IOPhysicalAddress>(phys), static_cast<IOByteCount>(size));
    if (!mem) return nullptr;
    IOMemoryMap *map = mem->map(kIOMapInhibitCache);
    mem->release();
    return map;
}

bool initBpmp(tegra_bpmp_t *bpmp, IOMemoryMap **hspMap,
              IOMemoryMap **txMap, IOMemoryMap **rxMap) {
    *hspMap = mapPhys(TEGRA234_HSP_TOP0_PHYS, TEGRA234_HSP_TOP0_SIZE);
    *txMap = mapPhys(TEGRA234_BPMP_SHMEM_TX_PHYS, TEGRA234_BPMP_SHMEM_TX_SIZE);
    *rxMap = mapPhys(TEGRA234_BPMP_SHMEM_RX_PHYS, TEGRA234_BPMP_SHMEM_RX_SIZE);
    if (!*hspMap || !*txMap || !*rxMap) {
        MISC_LOG("OrinPlatformMisc: BPMP MMIO map failed\n");
        return false;
    }
    auto *hsp = reinterpret_cast<volatile uint8_t *>((*hspMap)->getVirtualAddress());
    auto *tx = reinterpret_cast<volatile uint8_t *>((*txMap)->getVirtualAddress());
    auto *rx = reinterpret_cast<volatile uint8_t *>((*rxMap)->getVirtualAddress());
    if (tegra_bpmp_init(bpmp, hsp, TEGRA234_HSP_TOP0_SIZE, tx, rx, delayUsCb, nullptr) != 0) {
        MISC_LOG("OrinPlatformMisc: tegra_bpmp_init failed\n");
        return false;
    }
    const uint32_t txSt = *reinterpret_cast<volatile uint32_t *>(bpmp->tx_queue + 4U);
    if (txSt == TEGRA_IVC_STATE_ESTABLISHED) {
        bpmp->synced = 1U;
    }
    uint32_t reply = 0U;
    if (tegra_bpmp_ping(bpmp, 0x0046414EU, &reply) != 0) {
        if (tegra_bpmp_channel_sync(bpmp, 500000U) != 0 ||
            tegra_bpmp_ping(bpmp, 0x0046414EU, &reply) != 0) {
            MISC_LOG("OrinPlatformMisc: BPMP ping failed\n");
            return false;
        }
    }
    return true;
}

int readThermalTempMc(tegra_bpmp_t *bpmp, uint32_t zone, int32_t *outMc) {
    BpmpThermalGetTempReq req = {kTegraBpmpCmdThermalGetTemp, zone};
    BpmpThermalGetTempResp resp = {};
    int32_t bpmpErr = 0;
    int rc = tegra_bpmp_transfer(bpmp, kTegraBpmpMrqThermal,
                                 &req, sizeof(req),
                                 &resp, sizeof(resp),
                                 &bpmpErr, 250000U);
    if (rc != 0 || bpmpErr != 0) return (rc != 0) ? rc : bpmpErr;
    *outMc = resp.temp_mc;
    return 0;
}

uint32_t measureClusterKhz(volatile uint8_t *ccplex, uint32_t cluster) {
    const uint32_t off = orin_ccplex_actmon_offset(cluster, 0u);
    const uint64_t v0 = mmioRead64(ccplex, off);
    const uint32_t ref0 = static_cast<uint32_t>(v0 >> 32);
    const uint32_t core0 = static_cast<uint32_t>(v0 & 0xffffffffULL);
    for (uint32_t i = 0u; i < 4096u; ++i) {
        const uint64_t v1 = mmioRead64(ccplex, off);
        const uint32_t ref1 = static_cast<uint32_t>(v1 >> 32);
        const uint32_t core1 = static_cast<uint32_t>(v1 & 0xffffffffULL);
        const uint32_t dRef = ref1 - ref0;
        if (dRef >= kTegraCcplexActmonMinRefDelta) {
            return orin_cpufreq_measure_khz(core1 - core0, dRef, kTegraCcplexRefClkMhz);
        }
        IODelay(1);
    }
    return 0u;
}

void inspectAndBoostCpu(tegra_bpmp_t *bpmp, int32_t tjMc, bool tempValid) {
    const bool allowBoost = bootArgEnabled("cpu-boost");
    IOMemoryMap *ccplexMap = mapPhys(kTegraCcplexBase, kTegraCcplexSize);
    if (!ccplexMap || !ccplexMap->getVirtualAddress()) {
        if (ccplexMap) ccplexMap->release();
        MISC_LOG("OrinPlatformMisc: ccplex MMIO map failed\n");
        return;
    }
    auto *ccplex = reinterpret_cast<volatile uint8_t *>(ccplexMap->getVirtualAddress());

    for (uint32_t cl = 0u; cl < kTegraCcplexNumClusters; ++cl) {
        const uint32_t scratchOff = orin_ccplex_scratch_offset(cl, 0u);
        const uint16_t curNdiv = static_cast<uint16_t>(mmioRead32(ccplex, scratchOff) & kTegraCcplexNdivMask);
        const uint32_t measKhz = measureClusterKhz(ccplex, cl);

        BpmpCpuNdivLimitsReq req = {cl};
        BpmpCpuNdivLimitsResp lim = {};
        int32_t bpmpErr = 0;
        const int rc = tegra_bpmp_transfer(bpmp, kTegraBpmpMrqCpuNdivLimits,
                                           &req, sizeof(req),
                                           &lim, sizeof(lim),
                                           &bpmpErr, 250000U);
        if (rc != 0 || bpmpErr != 0) {
            MISC_LOG("OrinPlatformMisc: cpu cl=%u ndiv=%u meas=%uMHz limits_rc=%d err=%d\n",
                     cl, curNdiv, measKhz / 1000u, rc, bpmpErr);
            continue;
        }
        const uint32_t curKhz = orin_cpufreq_ndiv_to_khz(lim.ref_clk_hz, lim.mdiv, lim.pdiv, curNdiv);
        const uint32_t maxKhz = orin_cpufreq_ndiv_to_khz(lim.ref_clk_hz, lim.mdiv, lim.pdiv, lim.ndiv_max);
        const uint32_t effKhz = (measKhz > 0u) ? measKhz : curKhz;
        const bool doBoost = allowBoost &&
                             orin_cpu_should_boost(curNdiv, lim.ndiv_min, lim.ndiv_max,
                                                   effKhz, tjMc, tempValid);
        if (doBoost) {
            for (uint32_t core = 0u; core < kTegraCcplexCoresPerCluster; ++core) {
                mmioWrite32(ccplex, orin_ccplex_scratch_offset(cl, core), lim.ndiv_max);
            }
            IODelay(500);
            const uint16_t newNdiv = static_cast<uint16_t>(mmioRead32(ccplex, scratchOff) & kTegraCcplexNdivMask);
            const uint32_t newMeasKhz = measureClusterKhz(ccplex, cl);
            MISC_LOG("OrinPlatformMisc: cpu cl=%u boosted ndiv %u->%u (%uMHz->%uMHz, max=%uMHz)\n",
                     cl, curNdiv, newNdiv, measKhz / 1000u, newMeasKhz / 1000u, maxKhz / 1000u);
        } else {
            MISC_LOG("OrinPlatformMisc: cpu cl=%u ndiv=%u/%u cur=%uMHz meas=%uMHz max=%uMHz boost=%u\n",
                     cl, curNdiv, lim.ndiv_max, curKhz / 1000u, measKhz / 1000u,
                     maxKhz / 1000u, allowBoost ? 0u : 2u);
        }
    }
    ccplexMap->release();
}

void writeFanPwm(volatile uint8_t *pwmRegs, uint8_t duty, uint64_t pwmClkHz) {
    uint32_t csr = 0u;
    if (!orin_pwm_compute_csr(duty, pwmClkHz, kTegraFanPeriodNs, true, &csr)) return;
    mmioWrite32(pwmRegs, 0u, csr);
}

void platformMiscWorker(void *arg, wait_result_t wr) {
    (void)arg;
    (void)wr;

    if (bootArgEnabled("rtc")) {
        (void)orin_rtc_sync_wall_clock();
    } else {
        MISC_LOG("OrinPlatformMisc: rtc skipped (rtc=0)\n");
    }

    // Let early boot probes (NVMe/GPU/HDA/USB) claim BPMP first.
    IOSleep(2000);

    tegra_bpmp_t bpmp = {};
    IOMemoryMap *hspMap = nullptr;
    IOMemoryMap *txMap = nullptr;
    IOMemoryMap *rxMap = nullptr;
    if (!initBpmp(&bpmp, &hspMap, &txMap, &rxMap)) {
        if (rxMap) rxMap->release();
        if (txMap) txMap->release();
        if (hspMap) hspMap->release();
        thread_terminate(current_thread());
        return;
    }

    int32_t cpuMc = 0, gpuMc = 0, tjMc = 0;
    const bool cpuOk = (readThermalTempMc(&bpmp, kTegraThermalZoneCpu, &cpuMc) == 0);
    const bool gpuOk = (readThermalTempMc(&bpmp, kTegraThermalZoneGpu, &gpuMc) == 0);
    const bool tjOk = (readThermalTempMc(&bpmp, kTegraThermalZoneTjMax, &tjMc) == 0);
    MISC_LOG("OrinPlatformMisc: thermal cpu=%d.%dC(ok=%u) gpu=%d.%dC(ok=%u) tj=%d.%dC(ok=%u)\n",
             cpuMc / 1000, (cpuMc < 0 ? -cpuMc : cpuMc) % 1000 / 100, cpuOk ? 1u : 0u,
             gpuMc / 1000, (gpuMc < 0 ? -gpuMc : gpuMc) % 1000 / 100, gpuOk ? 1u : 0u,
             tjMc / 1000, (tjMc < 0 ? -tjMc : tjMc) % 1000 / 100, tjOk ? 1u : 0u);

    inspectAndBoostCpu(&bpmp, tjMc, tjOk);

    if (!bootArgEnabled("fan")) {
        MISC_LOG("OrinPlatformMisc: fan loop skipped (fan=0)\n");
        rxMap->release();
        txMap->release();
        hspMap->release();
        thread_terminate(current_thread());
        return;
    }

    IOMemoryMap *pwmMap = mapPhys(kTegraPwm3Base, kTegraPwm3Size);
    if (!pwmMap || !pwmMap->getVirtualAddress()) {
        if (pwmMap) pwmMap->release();
        MISC_LOG("OrinPlatformMisc: pwm3 MMIO map failed\n");
        rxMap->release();
        txMap->release();
        hspMap->release();
        thread_terminate(current_thread());
        return;
    }
    auto *pwmRegs = reinterpret_cast<volatile uint8_t *>(pwmMap->getVirtualAddress());
    (void)tegra_bpmp_clk_enable(&bpmp, kTegraPwm3ClkId);
    (void)tegra_bpmp_reset_deassert(&bpmp, kTegraPwm3ResetId);
    int64_t pwmClkHz = 0;
    if (tegra_bpmp_clk_get_rate(&bpmp, kTegraPwm3ClkId, &pwmClkHz) != 0 || pwmClkHz <= 0) {
        pwmClkHz = static_cast<int64_t>(kTegraFanDefaultPwmClkHz);
    }
    const uint32_t initCsr = mmioRead32(pwmRegs, 0u);
    uint8_t curPwm = orin_fan_pwm_from_csr(initCsr);
    if (curPwm < kOrinFanMinPwm) curPwm = kOrinFanMinPwm;
    MISC_LOG("OrinPlatformMisc: fan init csr=0x%08x pwm=%u clk=%lldHz\n",
             initCsr, curPwm, static_cast<long long>(pwmClkHz));

    uint32_t failsafeLogged = 0u;
    bool fanForcedInit = (initCsr == 0u);
    for (;;) {
        int32_t hotMc = 0;
        bool valid = (readThermalTempMc(&bpmp, kTegraThermalZoneTjMax, &hotMc) == 0);
        if (!valid) {
            valid = (readThermalTempMc(&bpmp, kTegraThermalZoneCpu, &hotMc) == 0);
        }
        uint8_t nextPwm = curPwm;
        if (!valid) {
            nextPwm = (curPwm > kOrinFanFailsafePwm) ? curPwm : kOrinFanFailsafePwm;
            if (!failsafeLogged) {
                MISC_LOG("OrinPlatformMisc: fan thermal read failed, failsafe pwm=%u\n", nextPwm);
                failsafeLogged = 1u;
            }
        } else {
            failsafeLogged = 0u;
            nextPwm = orin_fan_curve_pwm(hotMc, curPwm);
        }
        if (nextPwm != curPwm || fanForcedInit) {
            writeFanPwm(pwmRegs, nextPwm, static_cast<uint64_t>(pwmClkHz));
            MISC_LOG("OrinPlatformMisc: fan temp=%d.%dC pwm %u->%u\n",
                     hotMc / 1000, (hotMc < 0 ? -hotMc : hotMc) % 1000 / 100, curPwm, nextPwm);
            curPwm = nextPwm;
            fanForcedInit = false;
        }
        IOSleep(kOrinFanPollMs);
    }
}

} // namespace

extern "C" int orin_rtc_read_epoch(uint64_t *out_sec, uint32_t *out_usec) {
    if (!out_sec || !out_usec) return -1;
    if (!bootArgEnabled("rtc")) {
        MISC_LOG("OrinPlatformMisc: rtc skipped (rtc=0)\n");
        return -2;
    }
    uint32_t efiEpoch = 0;
    if (PE_parse_boot_argn("rtc-epoch", &efiEpoch, sizeof(efiEpoch)) &&
        orin_rtc_is_valid_epoch(efiEpoch)) {
        uint64_t nowAbs = 0;
        uint64_t nowNs = 0;
        clock_get_uptime(&nowAbs);
        absolutetime_to_nanoseconds(nowAbs, &nowNs);
        uint64_t upSec = nowNs / 1000000000ULL;
        uint32_t upUsec = static_cast<uint32_t>((nowNs % 1000000000ULL) / 1000ULL);
        *out_sec = static_cast<uint64_t>(efiEpoch) + upSec;
        *out_usec = upUsec;
        MISC_LOG("OrinPlatformMisc: rtc source=efi base=%u up=%llu.%06u\n",
                 efiEpoch, static_cast<unsigned long long>(upSec), upUsec);
        return 0;
    }
    IOMemoryMap *map = mapPhys(kTegraRtcBase, kTegraRtcSize);
    if (!map) {
        MISC_LOG("OrinPlatformMisc: rtc MMIO map failed\n");
        return -4;
    }
    auto *regs = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    // Follow Linux tegra_rtc_read_time(): read MILLI_SECONDS first to latch
    // SECONDS into SHADOW_SECONDS, then read SHADOW_SECONDS.
    uint32_t msec = mmioRead32(regs, kTegraRtcRegMilliSeconds);
    uint32_t shadowSec = mmioRead32(regs, kTegraRtcRegShadowSeconds);
    uint32_t directSec = mmioRead32(regs, kTegraRtcRegSeconds);
    map->release();

    if (!orin_rtc_parse_sample(msec, shadowSec, directSec, out_sec, out_usec)) {
        MISC_LOG("OrinPlatformMisc: rtc invalid/unavailable (msec=%u shadow=%u direct=%u)\n",
                 msec, shadowSec, directSec);
        return -5;
    }
    return 0;
}

extern "C" int orin_rtc_sync_wall_clock(void) {
    uint64_t sec = 0;
    uint32_t usec = 0;
    int rc = orin_rtc_read_epoch(&sec, &usec);
    if (rc != 0) return rc;
    clock_set_calendar_microtime(static_cast<clock_sec_t>(sec), static_cast<clock_usec_t>(usec));
    MISC_LOG("OrinPlatformMisc: rtc synced epoch=%llu.%06u\n",
             static_cast<unsigned long long>(sec), usec);
    return 0;
}

extern "C" void orin_platform_misc_start(void) {
    if (__atomic_exchange_n(&gStarted, 1, __ATOMIC_ACQ_REL) != 0) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(platformMiscWorker, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        MISC_LOG("OrinPlatformMisc: worker start failed\n");
    }
}
