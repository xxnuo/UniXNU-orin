// SPDX-License-Identifier: BSD-2-Clause-Patent
// Tegra234 RTC wall-clock initialization for Jetson AGX Orin 64G (macos-27.3-26C5035r).
// Reads rtc@c2a0000 (0x0c2a0000, size 0x10000) and seeds XNU wall time via
// clock_set_calendar_microtime() when epoch is in (2024-01-01, 2100-01-01).
// Gated by boot-arg rtc=<0|1> (default 1; rtc=0 skips MMIO access cleanly).
#include "OrinPlatformMisc.h"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" void clock_set_calendar_microtime(clock_sec_t secs, clock_usec_t microsecs);

namespace {

#define MISC_LOG(fmt, ...)                  \
    do {                                    \
        kprintf(fmt, ##__VA_ARGS__);        \
        IOLog(fmt, ##__VA_ARGS__);          \
    } while (0)

volatile int gStarted = 0;

static inline uint32_t mmioRead32(volatile uint32_t *base, uint32_t offset) {
    uint32_t val = base[offset / 4u];
    __asm__ volatile("dmb sy" ::: "memory");
    return val;
}

bool rtcEnabled() {
    unsigned val = 1u;
    if (PE_parse_boot_argn("rtc", &val, sizeof(val))) {
        return val != 0u;
    }
    return true;
}

void rtcSyncWorker(void *arg, wait_result_t wr) {
    (void)arg;
    (void)wr;
    (void)orin_rtc_sync_wall_clock();
    thread_terminate(current_thread());
}

} // namespace

extern "C" int orin_rtc_read_epoch(uint64_t *out_sec, uint32_t *out_usec) {
    if (!out_sec || !out_usec) return -1;
    if (!rtcEnabled()) {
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
    IODeviceMemory *mem = IODeviceMemory::withRange(kTegraRtcBase, kTegraRtcSize);
    if (!mem) {
        MISC_LOG("OrinPlatformMisc: rtc IODeviceMemory failed\n");
        return -3;
    }
    IOMemoryMap *map = mem->map(kIOMapInhibitCache);
    if (!map) {
        mem->release();
        MISC_LOG("OrinPlatformMisc: rtc MMIO map failed\n");
        return -4;
    }
    volatile uint32_t *regs = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
    // Follow Linux tegra_rtc_read_time(): read MILLI_SECONDS first to latch
    // SECONDS into SHADOW_SECONDS, then read SHADOW_SECONDS.
    uint32_t msec = mmioRead32(regs, kTegraRtcRegMilliSeconds);
    uint32_t shadowSec = mmioRead32(regs, kTegraRtcRegShadowSeconds);
    uint32_t directSec = mmioRead32(regs, kTegraRtcRegSeconds);
    map->release();
    mem->release();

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
    if (!rtcEnabled()) {
        MISC_LOG("OrinPlatformMisc: rtc skipped (rtc=0)\n");
        return;
    }
    thread_t thread = nullptr;
    if (kernel_thread_start(rtcSyncWorker, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        MISC_LOG("OrinPlatformMisc: rtc worker start failed\n");
    }
}
