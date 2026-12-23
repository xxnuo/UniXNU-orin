// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tegra234 RTC wall-clock helpers for Jetson AGX Orin 64G (macos-27.3-26C5035r).
// Register layout verified against nv-tegra drivers/rtc/rtc-tegra.c and tegra234.dtsi.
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

#ifdef __cplusplus
extern "C" {
#endif

int orin_rtc_read_epoch(uint64_t *out_sec, uint32_t *out_usec);
int orin_rtc_sync_wall_clock(void);
void orin_platform_misc_start(void);

#ifdef __cplusplus
}
#endif
