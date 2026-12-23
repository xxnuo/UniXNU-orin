// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tegra234 RTC wall-clock, CPU DVFS telemetry/boost, and BPMP thermal + PWM3 fan
// helpers for Jetson AGX Orin 64G (macos-27.3-26C5035r).
// Register layouts & IDs verified against nv-tegra:
//   - drivers/rtc/rtc-tegra.c, tegra234.dtsi (rtc@0c2a0000)
//   - drivers/cpufreq/tegra194-cpufreq.c (ccplex@0e000000, MRQ_CPU_NDIV_LIMITS=67)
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
static constexpr uint32_t kOrinCpuBoostThresholdKhz = 1800000u;
static constexpr int32_t  kOrinCpuBoostMaxTjMc = 75000;

// Tegra234 BPMP MRQ IDs & thermal zone IDs (bpmp-abi.h, tegra234-bpmp-thermal.h).
static constexpr uint32_t kTegraBpmpMrqThermal = 27u;
static constexpr uint32_t kTegraBpmpCmdThermalGetTemp = 1u;
static constexpr uint32_t kTegraBpmpMrqCpuNdivLimits = 67u;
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
static constexpr uint32_t kOrinFanPollMs = 5000u;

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

// Decide whether a safe boost write to ndiv_max should be performed.
static inline bool orin_cpu_should_boost(uint16_t cur_ndiv,
                                         uint16_t ndiv_min,
                                         uint16_t ndiv_max,
                                         uint32_t cur_khz,
                                         int32_t tj_mc,
                                         bool temp_valid) {
    if (ndiv_max == 0u || ndiv_max > kTegraCcplexNdivMask || ndiv_min > ndiv_max) return false;
    if (cur_ndiv >= ndiv_max) return false;
    if (cur_khz >= kOrinCpuBoostThresholdKhz) return false;
    if (temp_valid && tj_mc >= kOrinCpuBoostMaxTjMc) return false;
    return true;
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

#ifdef __cplusplus
}
#endif
