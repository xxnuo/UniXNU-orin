// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tegra234 RTC wall-clock, CPU DVFS telemetry/boost, and BPMP thermal + PWM3 fan
// helpers for Jetson AGX Orin 64G (macos-27.3-26C5035r).
// Register layouts & IDs verified against nv-tegra:
//   - drivers/rtc/rtc-tegra.c, tegra234.dtsi (rtc@0c2a0000)
//   - drivers/cpufreq/tegra194-cpufreq.c (ccplex@0e000000, MRQ_CPU_NDIV_LIMITS=67)
//   - include/soc/tegra/bpmp-abi.h (MRQ_QUERY_ABI=23, MRQ_EMC_DVFS_LATENCY=31, MRQ_BWMGR_INT=83)
//   - drivers/memory/tegra/tegra186-emc.c, tegra234.c:tegra234_mc_icc_set() (EMC DVFS via BWMGR_INT)
//   - include/dt-bindings/clock/tegra234-clock.h (TEGRA234_CLK_EMC=31), include/linux/tegra-icc.h
//   - drivers/pwm/pwm-tegra.c, tegra234-p3737-0000+p3701-0000.dts (pwm3@032a0000)
//   - include/dt-bindings/thermal/tegra234-bpmp-thermal.h (MRQ_THERMAL=27)
//   - /etc/nvfancontrol.conf (cool profile, TMARGIN enabled, Tj_max=105 C)
#pragma once

#include <stdint.h>

static constexpr uint64_t kTegraRtcBase = 0x0c2a0000ULL;
static constexpr uint64_t kTegraRtcSize = 0x10000ULL;

static constexpr uint32_t kTegraRtcRegBusy = 0x004u;
static constexpr uint32_t kTegraRtcRegSeconds = 0x008u;
static constexpr uint32_t kTegraRtcRegShadowSeconds = 0x00cu;
static constexpr uint32_t kTegraRtcRegMilliSeconds = 0x010u;

// Sanity bounds: [2024-01-01T00:00:00Z, 2100-01-01T00:00:00Z).
static constexpr uint64_t kOrinRtcMinEpoch = 1704067200ULL;
static constexpr uint64_t kOrinRtcMaxEpoch = 4102444800ULL;

// Tegra234 CCPLEX DVFS registers (ccplex@0e000000, size 0x60000).
static constexpr uint64_t kTegraCcplexBase = 0x0e000000ULL;
static constexpr uint64_t kTegraCcplexSize = 0x00060000ULL;
static constexpr uint32_t kTegraCcplexScratchBase = 0x02000u;
static constexpr uint32_t kTegraCcplexActmonBase = 0x39000u; /* 0x30000 + 0x9000 */
static constexpr uint32_t kTegraCcplexClusterStride = 0x10000u;
static constexpr uint32_t kTegraCcplexCoreStride = 8u;
static constexpr uint32_t kTegraCcplexNumClusters = 3u;
static constexpr uint32_t kTegraCcplexCoresPerCluster = 4u;
static constexpr uint32_t kTegraCcplexNdivMask = 0x1ffu;
static constexpr uint32_t kTegraCcplexRefClkMhz = 408u;
static constexpr uint32_t kTegraCcplexActmonMinRefDelta = 16000u;
static constexpr int32_t  kOrinCpuBoostMaxTjMc = 75000;      /* no boost write at/above 75 C */
static constexpr int32_t  kOrinCpuMidThrottleOnTjMc = 88000; /* intermediate NDIV=44 tier at 88..94 C */
static constexpr int32_t  kOrinCpuThrottleOnTjMc = 95000;    /* heavy NDIV=29 tier at/above 95 C */
static constexpr int32_t  kOrinCpuHeavyReleaseTjMc = 90000;  /* step back 29 -> 44 at/below 90 C */
static constexpr int32_t  kOrinCpuThrottleOffTjMc = 83000;   /* restore full NDIV=57 at/below 83 C */
static constexpr uint16_t kOrinCpuMidThrottleNdiv = 44u;     /* ~1.71 GHz intermediate tier */
static constexpr uint16_t kOrinCpuHeavyThrottleNdiv = 29u;   /* ~1.15 GHz emergency tier */

enum OrinCpuThermalTier : uint8_t {
    kOrinCpuThermalNormal = 0u,
    kOrinCpuThermalMid    = 1u,
    kOrinCpuThermalHeavy  = 2u,
};

// Tegra234 BPMP MRQ IDs & thermal zone IDs (bpmp-abi.h, tegra234-bpmp-thermal.h).
static constexpr uint32_t kTegraBpmpMrqThermal = 27u;
static constexpr uint32_t kTegraBpmpCmdThermalGetTemp = 1u;
static constexpr uint32_t kTegraBpmpMrqCpuNdivLimits = 67u;
static constexpr uint32_t kTegraBpmpMrqQueryAbi = 23u;
static constexpr uint32_t kTegraBpmpMrqEmcDvfsLatency = 31u;
static constexpr uint32_t kTegraBpmpMrqBwmgrInt = 83u;
static constexpr uint32_t kTegraBpmpCmdClkRoundRate = 3u;
static constexpr uint32_t kTegraBpmpCmdBwmgrIntQueryAbi = 1u;
static constexpr uint32_t kTegraBpmpCmdBwmgrIntCalcAndSet = 2u;
static constexpr uint32_t kTegraBpmpCmdBwmgrIntCapSet = 3u;
static constexpr uint8_t  kTegraBwmgrIntUnitKbps = 0u;
static constexpr uint8_t  kTegraBwmgrIntUnitKhz = 1u;
static constexpr uint32_t kTegraIccBpmpCpuCluster0 = 2u;     /* TEGRA_ICC_BPMP_CPU_CLUSTER0 */
static constexpr uint32_t kTegraClkEmc = 31u;                /* TEGRA234_CLK_EMC */
static constexpr uint32_t kTegraEmcDvfsLatencyMaxPairs = 14u;
/* AGX Orin 64G LPDDR5-6400 x256: BPMP EMC clock tops out at 3199 MHz (data-rate equivalent). */
static constexpr uint64_t kOrinEmcExpectedMaxHz = 3199000000ULL;
static constexpr uint32_t kOrinEmcDisplayMinFloorKhz = 1600000u; /* safe 4K@60 ISO minimum floor */
static constexpr uint32_t kOrinEmcGpuMidFloorKhz     = 2133000u;
static constexpr uint32_t kOrinEmcGpuHighFloorKhz    = 3199000u;
static constexpr uint32_t kTegraThermalZoneCpu = 0u;
static constexpr uint32_t kTegraThermalZoneGpu = 1u;
static constexpr uint32_t kTegraThermalZoneSoc0 = 5u;
static constexpr uint32_t kTegraThermalZoneSoc1 = 6u;
static constexpr uint32_t kTegraThermalZoneSoc2 = 7u;
static constexpr uint32_t kTegraThermalZoneTjMax = 8u;

// Tegra234 PWM3 cooling fan (pwm@032a0000, CLK_PWM3=107, RESET_PWM3=70).
static constexpr uint64_t kTegraPwm3Base = 0x032a0000ULL;
static constexpr uint64_t kTegraPwm3Size = 0x00010000ULL;
static constexpr uint32_t kTegraPwm3ClkId = 107u;
static constexpr uint32_t kTegraPwm3ResetId = 70u;
static constexpr uint32_t kTegraPwmEnableBit = 1u << 31;
static constexpr uint32_t kTegraPwmDutyShift = 16u;
static constexpr uint32_t kTegraPwmDutyMask = 0x1ffu; /* bits [24:16]; bit 24 = 100% */
static constexpr uint32_t kTegraPwmScaleMask = 0x1fffu;
static constexpr uint32_t kTegraFanPeriodNs = 45334u; /* ~22.058 kHz */
static constexpr uint64_t kTegraFanDefaultPwmClkHz = 408000000ULL; /* PLLP_OUT0 */
static constexpr uint8_t  kOrinFanMinPwm = 50u;
static constexpr uint8_t  kOrinFanFailsafePwm = 100u;
static constexpr uint32_t kOrinThermalPollNormalMs = 2000u;
static constexpr uint32_t kOrinThermalPollHotMs    = 1000u;
static constexpr int32_t  kOrinThermalPollHotTjMc  = 75000;
static constexpr uint32_t kOrinFanPollMs = kOrinThermalPollNormalMs;

static inline bool orin_rtc_is_valid_epoch(uint64_t sec) {
    return sec > kOrinRtcMinEpoch && sec < kOrinRtcMaxEpoch;
}

// Parse a Tegra RTC sample where MILLI_SECONDS was read immediately before
// SHADOW_SECONDS to latch a tear-free seconds snapshot. Falls back to direct
// SECONDS if shadow is out of the valid epoch window.
static inline bool orin_rtc_parse_sample(uint32_t msec_reg,
                                         uint32_t shadow_sec,
                                         uint32_t direct_sec,
                                         uint64_t *out_sec,
                                         uint32_t *out_usec) {
    if (!out_sec || !out_usec) return false;
    uint32_t msec = msec_reg & 0x3ffu;
    if (msec >= 1000u) msec = 0u;
    if (orin_rtc_is_valid_epoch(shadow_sec)) {
        *out_sec = shadow_sec;
        *out_usec = msec * 1000u;
        return true;
    }
    if (orin_rtc_is_valid_epoch(direct_sec)) {
        *out_sec = direct_sec;
        *out_usec = 0u;
        return true;
    }
    return false;
}

static inline uint32_t orin_ccplex_scratch_offset(uint32_t cluster, uint32_t core) {
    return kTegraCcplexScratchBase +
           (cluster * kTegraCcplexCoresPerCluster + core) * kTegraCcplexCoreStride;
}

static inline uint32_t orin_ccplex_actmon_offset(uint32_t cluster, uint32_t core) {
    return kTegraCcplexActmonBase +
           cluster * kTegraCcplexClusterStride +
           core * kTegraCcplexCoreStride;
}

// Matches tegra194-cpufreq.c:map_ndiv_to_freq() using integer arithmetic only.
static inline uint32_t orin_cpufreq_ndiv_to_khz(uint32_t ref_clk_hz,
                                                uint16_t mdiv,
                                                uint16_t pdiv,
                                                uint16_t ndiv) {
    const uint32_t div = static_cast<uint32_t>(pdiv) * static_cast<uint32_t>(mdiv);
    if (div == 0u || ref_clk_hz < 1000u) return 0u;
    return static_cast<uint32_t>((static_cast<uint64_t>(ref_clk_hz / 1000u) * ndiv) / div);
}

// Compute actual CPU frequency in kHz from Tegra234 ACTMON 64-bit counter deltas.
static inline uint32_t orin_cpufreq_measure_khz(uint32_t delta_core,
                                                uint32_t delta_ref,
                                                uint32_t ref_clk_mhz) {
    if (delta_ref == 0u || ref_clk_mhz == 0u) return 0u;
    return static_cast<uint32_t>(
        (static_cast<uint64_t>(delta_core) * static_cast<uint64_t>(ref_clk_mhz) * 1000ULL) /
        static_cast<uint64_t>(delta_ref));
}

static inline bool orin_cpu_limits_valid(uint16_t ndiv_min, uint16_t ndiv_max) {
    return ndiv_max != 0u && ndiv_max <= kTegraCcplexNdivMask && ndiv_min <= ndiv_max;
}

// MAXN: boost any cluster whose NDIV is below the BPMP ndiv_max (unless Tj is hot).
static inline bool orin_cpu_should_boost(uint16_t cur_ndiv,
                                         uint16_t ndiv_min,
                                         uint16_t ndiv_max,
                                         int32_t tj_mc,
                                         bool temp_valid) {
    if (!orin_cpu_limits_valid(ndiv_min, ndiv_max)) return false;
    if (cur_ndiv >= ndiv_max) return false;
    if (temp_valid && tj_mc >= kOrinCpuBoostMaxTjMc) return false;
    return true;
}

// Software thermal back-off NDIV helpers:
//   - kOrinCpuThermalNormal: ndiv_max (57 -> ~2.20 GHz)
//   - kOrinCpuThermalMid:    NDIV=44 (~1.71 GHz) for 88..94 C
//   - kOrinCpuThermalHeavy:  NDIV=29 (~1.15 GHz) for >= 95 C
static inline uint16_t orin_cpu_clamp_ndiv(uint16_t want, uint16_t ndiv_min, uint16_t ndiv_max) {
    if (want < ndiv_min) return ndiv_min;
    if (want > ndiv_max) return ndiv_max;
    return want;
}

static inline uint16_t orin_cpu_throttle_ndiv(uint16_t ndiv_min, uint16_t ndiv_max) {
    return orin_cpu_clamp_ndiv(kOrinCpuMidThrottleNdiv, ndiv_min, ndiv_max);
}

static inline OrinCpuThermalTier orin_cpu_thermal_tier_step(int32_t tj_mc,
                                                            bool temp_valid,
                                                            OrinCpuThermalTier prev) {
    if (!temp_valid) return prev;
    if (tj_mc >= kOrinCpuThrottleOnTjMc) return kOrinCpuThermalHeavy;
    if (tj_mc <= kOrinCpuThrottleOffTjMc) return kOrinCpuThermalNormal;
    if (prev == kOrinCpuThermalHeavy) {
        return (tj_mc <= kOrinCpuHeavyReleaseTjMc) ? kOrinCpuThermalMid : kOrinCpuThermalHeavy;
    }
    if (tj_mc >= kOrinCpuMidThrottleOnTjMc) return kOrinCpuThermalMid;
    return prev;
}

static inline bool orin_cpu_thermal_throttled(int32_t tj_mc, bool temp_valid, bool prev) {
    const OrinCpuThermalTier prevTier = prev ? kOrinCpuThermalMid : kOrinCpuThermalNormal;
    return orin_cpu_thermal_tier_step(tj_mc, temp_valid, prevTier) != kOrinCpuThermalNormal;
}

static inline uint16_t orin_cpu_tier_governor_ndiv(uint16_t base_ndiv,
                                                   uint16_t ndiv_min,
                                                   uint16_t ndiv_max,
                                                   bool boosted,
                                                   OrinCpuThermalTier tier) {
    uint16_t want = boosted ? ndiv_max : base_ndiv;
    if (tier == kOrinCpuThermalHeavy) {
        const uint16_t cap = orin_cpu_clamp_ndiv(kOrinCpuHeavyThrottleNdiv, ndiv_min, ndiv_max);
        if (want > cap) want = cap;
    } else if (tier == kOrinCpuThermalMid) {
        const uint16_t cap = orin_cpu_clamp_ndiv(kOrinCpuMidThrottleNdiv, ndiv_min, ndiv_max);
        if (want > cap) want = cap;
    }
    return want;
}

static inline uint16_t orin_cpu_governor_ndiv(uint16_t base_ndiv,
                                              uint16_t ndiv_min,
                                              uint16_t ndiv_max,
                                              bool boosted,
                                              bool throttled) {
    return orin_cpu_tier_governor_ndiv(
        base_ndiv, ndiv_min, ndiv_max, boosted,
        throttled ? kOrinCpuThermalMid : kOrinCpuThermalNormal);
}

static inline uint32_t orin_thermal_poll_interval_ms(int32_t max_temp_mc, bool temp_valid) {
    if (!temp_valid || max_temp_mc >= kOrinThermalPollHotTjMc) {
        return kOrinThermalPollHotMs;
    }
    return kOrinThermalPollNormalMs;
}

// Compute effective EMC floor (kHz) respecting the 1600 MHz display/system minimum floor
// so 4K@60Hz NVDisplay ISO scanout never underflows even when GPU is idle at 306 MHz.
static inline uint32_t orin_effective_emc_floor_khz(uint32_t gpu_floor_khz,
                                                    uint32_t sys_min_floor_khz,
                                                    uint32_t max_floor_khz) {
    uint32_t floor_khz = (gpu_floor_khz > sys_min_floor_khz) ? gpu_floor_khz : sys_min_floor_khz;
    if (floor_khz < kOrinEmcDisplayMinFloorKhz) {
        floor_khz = kOrinEmcDisplayMinFloorKhz;
    }
    if (max_floor_khz != 0u && floor_khz > max_floor_khz) {
        floor_khz = max_floor_khz;
    }
    return floor_khz;
}

// Pick the highest EMC DVFS node (kHz) from MRQ_EMC_DVFS_LATENCY pairs; 0 if none.
static inline uint64_t orin_emc_max_rate_hz(const uint32_t *freq_khz, uint32_t num_pairs) {
    if (!freq_khz) return 0u;
    if (num_pairs > kTegraEmcDvfsLatencyMaxPairs) num_pairs = kTegraEmcDvfsLatencyMaxPairs;
    uint32_t best = 0u;
    for (uint32_t i = 0u; i < num_pairs; ++i) {
        if (freq_khz[i] > best) best = freq_khz[i];
    }
    return static_cast<uint64_t>(best) * 1000ULL;
}

// EMC counts as "at max" within 1 MHz (BPMP reports e.g. 3199000000 vs table 3199000 kHz).
static inline bool orin_emc_needs_boost(int64_t cur_hz, uint64_t max_hz) {
    if (max_hz == 0u || cur_hz <= 0) return false;
    return static_cast<uint64_t>(cur_hz) + 1000000ULL < max_hz;
}

// Compute Tegra194/234 PWM CSR_0 register value matching drivers/pwm/pwm-tegra.c.
static inline bool orin_pwm_compute_csr(uint8_t duty_0_255,
                                        uint64_t clk_hz,
                                        uint32_t period_ns,
                                        bool enable,
                                        uint32_t *out_csr) {
    if (!out_csr || period_ns == 0u) return false;
    const uint64_t req_clk = (1000000000ULL * 256ULL) / static_cast<uint64_t>(period_ns);
    if (req_clk == 0u || clk_hz < req_clk) return false;
    // Round closest: (clk_hz + req_clk / 2) / req_clk - 1
    const uint64_t div_round = (clk_hz + (req_clk / 2ULL)) / req_clk;
    const uint64_t scale = (div_round > 0ULL) ? (div_round - 1ULL) : 0ULL;
    if (scale > kTegraPwmScaleMask) return false;
    const uint32_t duty_ticks = (duty_0_255 >= 255u) ? 256u : static_cast<uint32_t>(duty_0_255);
    *out_csr = (enable ? kTegraPwmEnableBit : 0u) |
               ((duty_ticks & kTegraPwmDutyMask) << kTegraPwmDutyShift) |
               static_cast<uint32_t>(scale & kTegraPwmScaleMask);
    return true;
}

static inline uint8_t orin_fan_pwm_from_csr(uint32_t csr) {
    const uint32_t ticks = (csr >> kTegraPwmDutyShift) & kTegraPwmDutyMask;
    return (ticks >= 255u) ? 255u : static_cast<uint8_t>(ticks);
}

// Cool thermal curve derived from Orin /etc/nvfancontrol.conf (TMARGIN enabled, Tj_max=105 C).
// Uses 3 C downward hysteresis and never drops below kOrinFanMinPwm while active.
static inline uint8_t orin_fan_curve_pwm(int32_t temp_mc, uint8_t prev_pwm) {
    uint8_t target = kOrinFanMinPwm;
    if (temp_mc >= 85000)      target = 255u;
    else if (temp_mc >= 75000) target = 204u;
    else if (temp_mc >= 70000) target = 178u;
    else if (temp_mc >= 60000) target = 100u;
    else if (temp_mc >= 50000) target = 60u;
    else if (temp_mc >= 35000) target = 55u;
    else                       target = kOrinFanMinPwm;

    if (target >= prev_pwm) return target;

    // Require 3 C cooling below the previous step threshold before ramping down.
    int32_t step_down_mc = 0;
    if (prev_pwm >= 255u)      step_down_mc = 82000;
    else if (prev_pwm >= 204u) step_down_mc = 72000;
    else if (prev_pwm >= 178u) step_down_mc = 67000;
    else if (prev_pwm >= 100u) step_down_mc = 57000;
    else if (prev_pwm >= 60u)  step_down_mc = 47000;
    else if (prev_pwm >= 55u)  step_down_mc = 32000;
    else                       return kOrinFanMinPwm;

    if (temp_mc > step_down_mc) return prev_pwm;
    return target;
}

#ifdef __cplusplus
extern "C" {
#endif

int orin_rtc_read_epoch(uint64_t *out_sec, uint32_t *out_usec);
int orin_rtc_sync_wall_clock(void);
void orin_platform_misc_start(void);
bool orin_get_gpu_temp_mc(int32_t *out_mc);
int orin_set_gpu_emc_floor_khz(uint32_t floor_khz);

#ifdef __cplusplus
}
#endif
