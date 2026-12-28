// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tegra234 RTC wall-clock, CPU DVFS telemetry/boost, and BPMP thermal + PWM3 fan
// control for Jetson AGX Orin 64G (macos-27.3-26C5035r).
//
// Boot-args (all optional; defaults fit within the 980 B boot-arg budget):
//   rtc=<0|1>        Wall-clock sync from UEFI rtc-epoch or rtc@0c2a0000 (default 1).
//   cpu-boost=<0|1>  MAXN: raise every cluster NDIV to BPMP ndiv_max (Tj < 75 C), with a
//                    5 s thermal back-off to 3/4 ndiv_max at Tj >= 95 C, restore <= 85 C.
//                    0 = telemetry only, no NDIV writes (default 1).
//   emc-boost=<0|1>  Raise EMC (LPDDR5) to the top BPMP DVFS node via MRQ_BWMGR_INT,
//                    falling back to MRQ_CLK set_rate (default 1).
//   fan=<0|1>        Thermal-reactive PWM3 cooling fan loop (default 1).
#include "OrinPlatformMisc.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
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

struct BpmpQueryAbiReq {
    uint32_t mrq;
} __attribute__((packed));

struct BpmpQueryAbiResp {
    int32_t status;
} __attribute__((packed));

struct BpmpEmcDvfsLatencyPair {
    uint32_t freq_khz;
    uint32_t latency_ns;
} __attribute__((packed));

struct BpmpEmcDvfsLatencyResp {
    uint32_t num_pairs;
    BpmpEmcDvfsLatencyPair pairs[kTegraEmcDvfsLatencyMaxPairs];
} __attribute__((packed));

struct BpmpBwmgrIntQueryAbi {
    uint32_t type;
} __attribute__((packed));

struct BpmpBwmgrIntCalcAndSet {
    uint32_t client_id;
    uint32_t niso_bw;
    uint32_t iso_bw;
    uint32_t mc_floor;
    uint8_t floor_unit;
} __attribute__((packed));

struct BpmpBwmgrIntCapSet {
    uint64_t rate;
} __attribute__((packed));

struct BpmpBwmgrIntReq {
    uint32_t cmd;
    union {
        BpmpBwmgrIntQueryAbi query_abi;
        BpmpBwmgrIntCalcAndSet calc;
        BpmpBwmgrIntCapSet cap;
    } u;
} __attribute__((packed));

struct BpmpBwmgrIntResp {
    uint64_t rate;
} __attribute__((packed));

struct BpmpClkRoundRateReq {
    uint32_t cmd_and_id;
    int32_t unused;
    int64_t rate;
} __attribute__((packed));

struct BpmpClkRoundRateResp {
    int64_t rate;
} __attribute__((packed));

static_assert(sizeof(BpmpEmcDvfsLatencyResp) == 116, "mrq_emc_dvfs_latency_response");
static_assert(sizeof(BpmpBwmgrIntReq) == 21, "mrq_bwmgr_int_request");
static_assert(sizeof(BpmpClkRoundRateReq) == 16, "mrq_clk round_rate request");

struct CpuClusterState {
    bool valid;
    bool boosted;      // ndiv_max requested (boot or deferred until Tj < 75 C)
    uint16_t baseNdiv; // NDIV inherited from UEFI/BPMP at boot
    uint16_t ndivMin;
    uint16_t ndivMax;
    uint16_t lastNdiv; // last NDIV written / observed
    uint32_t refClkHz;
    uint16_t mdiv;
    uint16_t pdiv;
};

struct CpuGovernor {
    IOMemoryMap *ccplexMap;
    volatile uint8_t *ccplex;
    bool allowBoost;
    OrinCpuThermalTier thermalTier;
    CpuClusterState cl[kTegraCcplexNumClusters];
};

enum EmcControlMode : uint8_t {
    kEmcModeNone       = 0u,
    kEmcModeBwmgrKhz   = 1u,
    kEmcModeBwmgrKbps  = 2u,
    kEmcModeClkSetRate = 3u,
};

volatile int gStarted = 0;
int32_t gOrinGpuTempMc = 0;
int gOrinGpuTempValid = 0;

IOLock *gEmcLock = nullptr;
tegra_bpmp_t gMiscBpmp = {};
bool gEmcReady = false;
bool gEmcAllowControl = true;
EmcControlMode gEmcMode = kEmcModeNone;
uint32_t gEmcMaxKhz = static_cast<uint32_t>(kOrinEmcExpectedMaxHz / 1000ULL);
uint32_t gEmcSysMinFloorKhz = kOrinEmcDisplayMinFloorKhz;
uint32_t gPendingGpuEmcFloorKhz = 0u;
uint32_t gAppliedEmcFloorKhz = 0u;

bool miscDebugEnabled() {
    static int cached = -1;
    if (cached < 0) {
        unsigned v = 0u;
        cached = ((PE_parse_boot_argn("orin-misc-debug", &v, sizeof(v)) && v != 0u) ||
                  (PE_parse_boot_argn("nvidia-gpu-debug", &v, sizeof(v)) && v != 0u)) ? 1 : 0;
    }
    return cached == 1;
}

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

uint32_t clusterNdivToKhz(const CpuClusterState &s, uint16_t ndiv) {
    return orin_cpufreq_ndiv_to_khz(s.refClkHz, s.mdiv, s.pdiv, ndiv);
}

// Same as Linux tegra234_set_cpu_ndiv(): write NDIV into every core's scratch slot.
void writeClusterNdiv(volatile uint8_t *ccplex, uint32_t cl, uint16_t ndiv) {
    for (uint32_t core = 0u; core < kTegraCcplexCoresPerCluster; ++core) {
        mmioWrite32(ccplex, orin_ccplex_scratch_offset(cl, core), ndiv);
    }
}

void inspectAndBoostCpu(tegra_bpmp_t *bpmp, CpuGovernor *gov, int32_t tjMc, bool tempValid) {
    const bool allowBoost = bootArgEnabled("cpu-boost");
    gov->allowBoost = allowBoost;
    IOMemoryMap *ccplexMap = mapPhys(kTegraCcplexBase, kTegraCcplexSize);
    if (!ccplexMap || !ccplexMap->getVirtualAddress()) {
        if (ccplexMap) ccplexMap->release();
        MISC_LOG("OrinPlatformMisc: ccplex MMIO map failed\n");
        return;
    }
    auto *ccplex = reinterpret_cast<volatile uint8_t *>(ccplexMap->getVirtualAddress());
    gov->ccplexMap = ccplexMap;
    gov->ccplex = ccplex;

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
        CpuClusterState &s = gov->cl[cl];
        s.valid = orin_cpu_limits_valid(lim.ndiv_min, lim.ndiv_max);
        s.baseNdiv = curNdiv;
        s.lastNdiv = curNdiv;
        s.ndivMin = lim.ndiv_min;
        s.ndivMax = lim.ndiv_max;
        s.refClkHz = lim.ref_clk_hz;
        s.mdiv = lim.mdiv;
        s.pdiv = lim.pdiv;
        const uint32_t curKhz = clusterNdivToKhz(s, curNdiv);
        const uint32_t maxKhz = clusterNdivToKhz(s, lim.ndiv_max);
        const bool doBoost = allowBoost &&
                             orin_cpu_should_boost(curNdiv, lim.ndiv_min, lim.ndiv_max, tjMc, tempValid);
        if (doBoost) {
            writeClusterNdiv(ccplex, cl, lim.ndiv_max);
            s.boosted = true;
            s.lastNdiv = lim.ndiv_max;
            IODelay(500);
            const uint16_t newNdiv = static_cast<uint16_t>(mmioRead32(ccplex, scratchOff) & kTegraCcplexNdivMask);
            const uint32_t newMeasKhz = measureClusterKhz(ccplex, cl);
            MISC_LOG("OrinPlatformMisc: cpu cl=%u boosted ndiv %u->%u (%uMHz->%uMHz, max=%uMHz)\n",
                     cl, curNdiv, newNdiv, measKhz / 1000u, newMeasKhz / 1000u, maxKhz / 1000u);
        } else {
            // boost=0 at max, 1 deferred (Tj hot / invalid limits), 2 disabled by cpu-boost=0.
            const unsigned why = !allowBoost ? 2u : (curNdiv >= lim.ndiv_max ? 0u : 1u);
            MISC_LOG("OrinPlatformMisc: cpu cl=%u ndiv=%u/%u cur=%uMHz meas=%uMHz max=%uMHz boost=%u\n",
                     cl, curNdiv, lim.ndiv_max, curKhz / 1000u, measKhz / 1000u, maxKhz / 1000u, why);
        }
    }
}

// Adaptive 1s/2s governor step: deferred boost once Tj < 75 C, 3-tier thermal NDIV ladder
// (NDIV=57 normal, NDIV=44 at 88..94 C, NDIV=29 at >= 95 C, restore <= 83 C).
const char *cpuThermalTierName(OrinCpuThermalTier tier) {
    switch (tier) {
    case kOrinCpuThermalHeavy: return "heavy-throttle";
    case kOrinCpuThermalMid:   return "mid-throttle";
    default:                   return "restore";
    }
}

void cpuGovernorStep(CpuGovernor *gov, int32_t hotMc, bool valid) {
    const OrinCpuThermalTier tier = orin_cpu_thermal_tier_step(hotMc, valid, gov->thermalTier);
    if (tier != gov->thermalTier) {
        MISC_LOG("OrinPlatformMisc: cpu thermal %s (tier=%u) at %d.%dC\n",
                 cpuThermalTierName(tier), static_cast<unsigned>(tier),
                 hotMc / 1000, (hotMc < 0 ? -hotMc : hotMc) % 1000 / 100);
    }
    gov->thermalTier = tier;
    for (uint32_t cl = 0u; cl < kTegraCcplexNumClusters; ++cl) {
        CpuClusterState &s = gov->cl[cl];
        if (!s.valid) continue;
        if (!s.boosted && valid &&
            orin_cpu_should_boost(s.baseNdiv, s.ndivMin, s.ndivMax, hotMc, valid)) {
            s.boosted = true;
        }
        const uint16_t want = orin_cpu_tier_governor_ndiv(
            s.baseNdiv, s.ndivMin, s.ndivMax, s.boosted, tier);
        if (want == s.lastNdiv) continue;
        writeClusterNdiv(gov->ccplex, cl, want);
        MISC_LOG("OrinPlatformMisc: cpu cl=%u ndiv %u->%u (%uMHz) tj=%d.%dC\n", cl, s.lastNdiv, want,
                 clusterNdivToKhz(s, want) / 1000u, hotMc / 1000, (hotMc < 0 ? -hotMc : hotMc) % 1000 / 100);
        s.lastNdiv = want;
    }
}

bool bpmpMrqSupported(tegra_bpmp_t *bpmp, uint32_t mrq) {
    BpmpQueryAbiReq req = {mrq};
    BpmpQueryAbiResp resp = {-1};
    int32_t err = 0;
    const int rc = tegra_bpmp_transfer(bpmp, kTegraBpmpMrqQueryAbi, &req, sizeof(req),
                                       &resp, sizeof(resp), &err, 250000U);
    return rc == 0 && err == 0 && resp.status == 0;
}

int bwmgrIntTransfer(tegra_bpmp_t *bpmp, const BpmpBwmgrIntReq &req, uint64_t *rateHz, int32_t *bpmpErr) {
    BpmpBwmgrIntResp resp = {};
    *bpmpErr = 0;
    const int rc = tegra_bpmp_transfer(bpmp, kTegraBpmpMrqBwmgrInt, &req, sizeof(req),
                                       &resp, sizeof(resp), bpmpErr, 250000U);
    if (rateHz) *rateHz = resp.rate;
    return rc;
}

int bwmgrCalcAndSetFloor(tegra_bpmp_t *bpmp, uint32_t floor, uint8_t unit, uint64_t *rateHz, int32_t *bpmpErr) {
    BpmpBwmgrIntReq req = {};
    req.cmd = kTegraBpmpCmdBwmgrIntCalcAndSet;
    req.u.calc.client_id = kTegraIccBpmpCpuCluster0;
    req.u.calc.mc_floor = floor;
    req.u.calc.floor_unit = unit;
    return bwmgrIntTransfer(bpmp, req, rateHz, bpmpErr);
}

int64_t emcRateHz(tegra_bpmp_t *bpmp) {
    int64_t hz = 0;
    return (tegra_bpmp_clk_get_rate(bpmp, kTegraClkEmc, &hz) == 0) ? hz : -1;
}

int applyEmcFloorKhzLocked(tegra_bpmp_t *bpmp, uint32_t targetKhz, uint64_t *appliedRateHzOut) {
    if (!bpmp || targetKhz == 0u) return -1;
    int32_t err = 0;
    uint64_t rateHz = 0u;
    int rc = -1;

    if (gEmcMode == kEmcModeBwmgrKhz) {
        rc = bwmgrCalcAndSetFloor(bpmp, targetKhz, kTegraBwmgrIntUnitKhz, &rateHz, &err);
        if (rc == 0 && err == 0) {
            if (appliedRateHzOut) *appliedRateHzOut = rateHz;
            return 0;
        }
    } else if (gEmcMode == kEmcModeBwmgrKbps) {
        const uint64_t kbps64 = static_cast<uint64_t>(targetKhz) * 32ULL;
        const uint32_t kbps = (kbps64 > 0xffffffffULL) ? 0xffffffffu : static_cast<uint32_t>(kbps64);
        rc = bwmgrCalcAndSetFloor(bpmp, kbps, kTegraBwmgrIntUnitKbps, &rateHz, &err);
        if (rc == 0 && err == 0) {
            if (appliedRateHzOut) *appliedRateHzOut = rateHz;
            return 0;
        }
    } else if (gEmcMode == kEmcModeClkSetRate) {
        int64_t actual = 0;
        rc = tegra_bpmp_clk_set_rate(bpmp, kTegraClkEmc, static_cast<int64_t>(targetKhz) * 1000LL, &actual);
        if (rc == 0) {
            if (appliedRateHzOut) *appliedRateHzOut = (actual > 0) ? static_cast<uint64_t>(actual) : (static_cast<uint64_t>(targetKhz) * 1000ULL);
            return 0;
        }
    }
    return (rc != 0) ? rc : ((err != 0) ? err : -1);
}

// Linux tegra234 path: tegra186-emc probes MRQ_EMC_DVFS_LATENCY for the rate table, and EMC
// DVFS is owned by BPMP-FW, driven through tegra234_mc_icc_set() -> MRQ_BWMGR_INT CALC_AND_SET.
void inspectAndBoostEmc(tegra_bpmp_t *bpmp, int32_t tjMc, bool tempValid) {
    const bool allow = bootArgEnabled("emc-boost");
    gEmcAllowControl = allow;
    const int64_t curHz = emcRateHz(bpmp);

    uint64_t maxHz = 0u;
    uint32_t pairs = 0u;
    uint32_t minKhz = 0u;
    const char *src = "none";
    if (bpmpMrqSupported(bpmp, kTegraBpmpMrqEmcDvfsLatency)) {
        BpmpEmcDvfsLatencyResp lat = {};
        int32_t err = 0;
        const int rc = tegra_bpmp_transfer(bpmp, kTegraBpmpMrqEmcDvfsLatency, nullptr, 0u,
                                           &lat, sizeof(lat), &err, 250000U);
        if (rc == 0 && err == 0) {
            uint32_t freqs[kTegraEmcDvfsLatencyMaxPairs] = {};
            pairs = (lat.num_pairs > kTegraEmcDvfsLatencyMaxPairs) ? kTegraEmcDvfsLatencyMaxPairs : lat.num_pairs;
            for (uint32_t i = 0u; i < pairs; ++i) {
                freqs[i] = lat.pairs[i].freq_khz;
                if (minKhz == 0u || freqs[i] < minKhz) minKhz = freqs[i];
                MISC_LOG("OrinPlatformMisc: emc dvfs[%u] %uMHz lat=%uns\n",
                         i, freqs[i] / 1000u, lat.pairs[i].latency_ns);
            }
            maxHz = orin_emc_max_rate_hz(freqs, pairs);
            if (maxHz) src = "dvfs";
        } else {
            MISC_LOG("OrinPlatformMisc: emc dvfs latency rc=%d err=%d\n", rc, err);
        }
    }
    if (maxHz == 0u) {
        BpmpClkRoundRateReq req = {(kTegraBpmpCmdClkRoundRate << 24) | kTegraClkEmc, 0,
                                   static_cast<int64_t>(kOrinEmcExpectedMaxHz)};
        BpmpClkRoundRateResp resp = {};
        int32_t err = 0;
        if (tegra_bpmp_transfer(bpmp, BPMP_MRQ_CLK, &req, sizeof(req), &resp, sizeof(resp),
                                &err, 250000U) == 0 && err == 0 && resp.rate > 0) {
            maxHz = static_cast<uint64_t>(resp.rate);
            src = "round";
        }
    }
    MISC_LOG("OrinPlatformMisc: emc cur=%lldMHz max=%lluMHz min=%uMHz src=%s pairs=%u boost=%u\n",
             static_cast<long long>(curHz / 1000000), static_cast<unsigned long long>(maxHz / 1000000ULL),
             minKhz / 1000u, src, pairs, allow ? 1u : 0u);
    if (!allow || maxHz == 0u) return;

    const uint32_t maxKhz = static_cast<uint32_t>(maxHz / 1000ULL);
    gEmcMaxKhz = maxKhz;

    // Probe which BPMP EMC control mechanism works on this firmware (BWMGR kHz, BWMGR kBps, or CLK_EMC).
    EmcControlMode detectedMode = kEmcModeNone;
    if (bpmpMrqSupported(bpmp, kTegraBpmpMrqBwmgrInt)) {
        BpmpBwmgrIntReq q = {};
        q.cmd = kTegraBpmpCmdBwmgrIntQueryAbi;
        q.u.query_abi.type = kTegraBpmpCmdBwmgrIntCalcAndSet;
        int32_t err = 0;
        uint64_t rate = 0u;
        int rc = bwmgrIntTransfer(bpmp, q, nullptr, &err);
        if (rc == 0 && err == 0) {
            BpmpBwmgrIntReq cap = {};
            cap.cmd = kTegraBpmpCmdBwmgrIntCapSet;
            cap.u.cap.rate = maxHz;
            (void)bwmgrIntTransfer(bpmp, cap, nullptr, &err);

            rc = bwmgrCalcAndSetFloor(bpmp, maxKhz, kTegraBwmgrIntUnitKhz, &rate, &err);
            MISC_LOG("OrinPlatformMisc: emc bwmgr floor=%ukHz rc=%d err=%d rate=%lluMHz\n",
                     maxKhz, rc, err, static_cast<unsigned long long>(rate / 1000000ULL));
            if (rc == 0 && err == 0 && rate + 1000000ULL >= maxHz) {
                detectedMode = kEmcModeBwmgrKhz;
            } else {
                const uint64_t kbps64 = static_cast<uint64_t>(maxKhz) * 32ULL;
                const uint32_t kbps = (kbps64 > 0xffffffffULL) ? 0xffffffffu : static_cast<uint32_t>(kbps64);
                rc = bwmgrCalcAndSetFloor(bpmp, kbps, kTegraBwmgrIntUnitKbps, &rate, &err);
                MISC_LOG("OrinPlatformMisc: emc bwmgr floor=%ukBps rc=%d err=%d rate=%lluMHz\n",
                         kbps, rc, err, static_cast<unsigned long long>(rate / 1000000ULL));
                if (rc == 0 && err == 0 && rate + 1000000ULL >= maxHz) {
                    detectedMode = kEmcModeBwmgrKbps;
                }
            }
        } else {
            MISC_LOG("OrinPlatformMisc: emc bwmgr calc_and_set unsupported rc=%d err=%d\n", rc, err);
        }
    } else {
        MISC_LOG("OrinPlatformMisc: emc MRQ_BWMGR_INT unsupported\n");
    }

    IOSleep(5);
    int64_t nowHz = emcRateHz(bpmp);
    if (detectedMode == kEmcModeNone || orin_emc_needs_boost(nowHz, maxHz)) {
        int64_t actual = 0;
        const int rc = tegra_bpmp_clk_set_rate(bpmp, kTegraClkEmc, static_cast<int64_t>(maxHz), &actual);
        MISC_LOG("OrinPlatformMisc: emc clk set_rate rc=%d err=%d actual=%lldMHz\n",
                 rc, bpmp->last_bpmp_err, static_cast<long long>(actual / 1000000));
        if (rc == 0) {
            detectedMode = kEmcModeClkSetRate;
        }
        IOSleep(5);
        nowHz = emcRateHz(bpmp);
    }

    if (gEmcLock) IOLockLock(gEmcLock);
    gEmcMode = detectedMode;
    gAppliedEmcFloorKhz = maxKhz;
    gEmcReady = (detectedMode != kEmcModeNone);

    // Apply any GPU DVFS floor requested while platformMiscWorker was in its 2s startup delay,
    // or step down if boot Tj is already in thermal throttle territory.
    uint32_t initialTargetKhz = maxKhz;
    const uint32_t pendingGpuKhz = __atomic_load_n(&gPendingGpuEmcFloorKhz, __ATOMIC_ACQUIRE);
    if (pendingGpuKhz != 0u) {
        initialTargetKhz = orin_effective_emc_floor_khz(pendingGpuKhz, gEmcSysMinFloorKhz, gEmcMaxKhz);
    } else if (tempValid && tjMc >= kOrinCpuThrottleOnTjMc) {
        initialTargetKhz = orin_effective_emc_floor_khz(kOrinEmcDisplayMinFloorKhz, gEmcSysMinFloorKhz, gEmcMaxKhz);
    }
    if (gEmcReady && initialTargetKhz != gAppliedEmcFloorKhz) {
        uint64_t appliedHz = 0u;
        if (applyEmcFloorKhzLocked(bpmp, initialTargetKhz, &appliedHz) == 0) {
            gAppliedEmcFloorKhz = initialTargetKhz;
            nowHz = (appliedHz > 0u) ? static_cast<int64_t>(appliedHz) : emcRateHz(bpmp);
        }
    }
    if (gEmcLock) IOLockUnlock(gEmcLock);

    MISC_LOG("OrinPlatformMisc: emc %lldMHz->%lldMHz (max=%lluMHz mode=%u floor=%ukHz)\n",
             static_cast<long long>(curHz / 1000000), static_cast<long long>(nowHz / 1000000),
             static_cast<unsigned long long>(maxHz / 1000000ULL),
             static_cast<unsigned>(detectedMode), gAppliedEmcFloorKhz);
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

    IOMemoryMap *hspMap = nullptr;
    IOMemoryMap *txMap = nullptr;
    IOMemoryMap *rxMap = nullptr;
    if (!initBpmp(&gMiscBpmp, &hspMap, &txMap, &rxMap)) {
        if (rxMap) rxMap->release();
        if (txMap) txMap->release();
        if (hspMap) hspMap->release();
        thread_terminate(current_thread());
        return;
    }

    int32_t cpuMc = 0, gpuMc = 0, tjMc = 0;
    const bool cpuOk = (readThermalTempMc(&gMiscBpmp, kTegraThermalZoneCpu, &cpuMc) == 0);
    const bool gpuOk = (readThermalTempMc(&gMiscBpmp, kTegraThermalZoneGpu, &gpuMc) == 0);
    const bool tjOk = (readThermalTempMc(&gMiscBpmp, kTegraThermalZoneTjMax, &tjMc) == 0);
    if (gpuOk) {
        __atomic_store_n(&gOrinGpuTempMc, gpuMc, __ATOMIC_RELAXED);
        __atomic_store_n(&gOrinGpuTempValid, 1, __ATOMIC_RELEASE);
    }
    MISC_LOG("OrinPlatformMisc: thermal cpu=%d.%dC(ok=%u) gpu=%d.%dC(ok=%u) tj=%d.%dC(ok=%u)\n",
             cpuMc / 1000, (cpuMc < 0 ? -cpuMc : cpuMc) % 1000 / 100, cpuOk ? 1u : 0u,
             gpuMc / 1000, (gpuMc < 0 ? -gpuMc : gpuMc) % 1000 / 100, gpuOk ? 1u : 0u,
             tjMc / 1000, (tjMc < 0 ? -tjMc : tjMc) % 1000 / 100, tjOk ? 1u : 0u);

    CpuGovernor gov = {};
    inspectAndBoostCpu(&gMiscBpmp, &gov, tjMc, tjOk);
    inspectAndBoostEmc(&gMiscBpmp, tjMc, tjOk);

    bool govOn = gov.allowBoost && gov.ccplex != nullptr;
    bool anyCluster = false;
    for (uint32_t cl = 0u; cl < kTegraCcplexNumClusters; ++cl) anyCluster = anyCluster || gov.cl[cl].valid;
    govOn = govOn && anyCluster;

    bool fanOn = bootArgEnabled("fan");
    if (!fanOn) MISC_LOG("OrinPlatformMisc: fan loop skipped (fan=0)\n");
    IOMemoryMap *pwmMap = nullptr;
    volatile uint8_t *pwmRegs = nullptr;
    if (fanOn) {
        pwmMap = mapPhys(kTegraPwm3Base, kTegraPwm3Size);
        if (!pwmMap || !pwmMap->getVirtualAddress()) {
            if (pwmMap) pwmMap->release();
            pwmMap = nullptr;
            MISC_LOG("OrinPlatformMisc: pwm3 MMIO map failed\n");
            fanOn = false;
        } else {
            pwmRegs = reinterpret_cast<volatile uint8_t *>(pwmMap->getVirtualAddress());
        }
    }

    int64_t pwmClkHz = 0;
    uint8_t curPwm = kOrinFanMinPwm;
    bool fanForcedInit = false;
    if (fanOn) {
        (void)tegra_bpmp_clk_enable(&gMiscBpmp, kTegraPwm3ClkId);
        (void)tegra_bpmp_reset_deassert(&gMiscBpmp, kTegraPwm3ResetId);
        if (tegra_bpmp_clk_get_rate(&gMiscBpmp, kTegraPwm3ClkId, &pwmClkHz) != 0 || pwmClkHz <= 0) {
            pwmClkHz = static_cast<int64_t>(kTegraFanDefaultPwmClkHz);
        }
        const uint32_t initCsr = mmioRead32(pwmRegs, 0u);
        curPwm = orin_fan_pwm_from_csr(initCsr);
        if (curPwm < kOrinFanMinPwm) curPwm = kOrinFanMinPwm;
        fanForcedInit = (initCsr == 0u);
        MISC_LOG("OrinPlatformMisc: fan init csr=0x%08x pwm=%u clk=%lldHz\n",
                 initCsr, curPwm, static_cast<long long>(pwmClkHz));
    }

    uint32_t failsafeLogged = 0u;
    for (;;) {
        int32_t hotMc = 0;
        bool valid = (readThermalTempMc(&gMiscBpmp, kTegraThermalZoneTjMax, &hotMc) == 0);
        if (!valid) {
            valid = (readThermalTempMc(&gMiscBpmp, kTegraThermalZoneCpu, &hotMc) == 0);
        }
        int32_t loopGpuMc = 0;
        const bool gpuReadOk = (readThermalTempMc(&gMiscBpmp, kTegraThermalZoneGpu, &loopGpuMc) == 0);
        if (gpuReadOk) {
            __atomic_store_n(&gOrinGpuTempMc, loopGpuMc, __ATOMIC_RELAXED);
            __atomic_store_n(&gOrinGpuTempValid, 1, __ATOMIC_RELEASE);
        }
        int32_t maxTempMc = hotMc;
        if (gpuReadOk && (!valid || loopGpuMc > maxTempMc)) {
            maxTempMc = loopGpuMc;
        }
        const uint32_t pollMs = orin_thermal_poll_interval_ms(maxTempMc, valid || gpuReadOk);
        if (govOn) cpuGovernorStep(&gov, hotMc, valid);
        if (!fanOn) {
            IOSleep(pollMs);
            continue;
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
        IOSleep(pollMs);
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

extern "C" bool orin_get_gpu_temp_mc(int32_t *out_mc) {
    if (!out_mc) return false;
    if (!__atomic_load_n(&gOrinGpuTempValid, __ATOMIC_ACQUIRE)) return false;
    *out_mc = __atomic_load_n(&gOrinGpuTempMc, __ATOMIC_RELAXED);
    return true;
}

extern "C" int orin_set_gpu_emc_floor_khz(uint32_t floor_khz) {
    const uint32_t clampedEarly = orin_effective_emc_floor_khz(
        floor_khz, kOrinEmcDisplayMinFloorKhz, 0u);
    __atomic_store_n(&gPendingGpuEmcFloorKhz, clampedEarly, __ATOMIC_RELEASE);

    if (!gEmcLock) {
        return 0;
    }
    IOLockLock(gEmcLock);
    if (!gEmcAllowControl || !gEmcReady) {
        IOLockUnlock(gEmcLock);
        return 0;
    }
    const uint32_t targetKhz = orin_effective_emc_floor_khz(
        floor_khz, gEmcSysMinFloorKhz, gEmcMaxKhz);
    if (targetKhz == gAppliedEmcFloorKhz) {
        IOLockUnlock(gEmcLock);
        return 0;
    }
    const uint32_t prevKhz = gAppliedEmcFloorKhz;
    uint64_t appliedHz = 0u;
    const int rc = applyEmcFloorKhzLocked(&gMiscBpmp, targetKhz, &appliedHz);
    if (rc == 0) {
        gAppliedEmcFloorKhz = targetKhz;
    }
    IOLockUnlock(gEmcLock);

    if (rc != 0) {
        MISC_LOG("OrinPlatformMisc: gpu emc floor %u->%ukHz failed rc=%d\n", prevKhz, targetKhz, rc);
    } else if (miscDebugEnabled()) {
        MISC_LOG("OrinPlatformMisc: gpu emc floor %u->%ukHz (rate=%lluMHz)\n",
                 prevKhz, targetKhz, static_cast<unsigned long long>(appliedHz / 1000000ULL));
    }
    return rc;
}

extern "C" void orin_platform_misc_start(void) {
    if (__atomic_exchange_n(&gStarted, 1, __ATOMIC_ACQ_REL) != 0) return;
    gEmcLock = IOLockAlloc();
    thread_t thread = nullptr;
    if (kernel_thread_start(platformMiscWorker, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        MISC_LOG("OrinPlatformMisc: worker start failed\n");
    }
}
