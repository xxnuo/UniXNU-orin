/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Boot-progress and optional Adreno/Sheng DPU/trace no-op stubs for macOS 27.3
 * (26C5035r) on Jetson AGX Orin 64G. The arm64e static kernel link rejects
 * unresolved weak_import references from libNativeLegacyDisplay.late.a. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

char boot_progress_ext[8][48];

int boot_progress_prepare_scanout(void) {
    return 1;
}

void boot_progress_cancel_scanout(void) {}

void boot_progress_stage(const char *stage) {
    (void)stage;
}

int boot_progress_pulse_anchor(uintptr_t vaddr, uint64_t bytes, unsigned width,
                               unsigned height, unsigned row_bytes) {
    (void)vaddr;
    (void)bytes;
    (void)width;
    (void)height;
    (void)row_bytes;
    return 0;
}

__attribute__((weak)) bool native_adreno_both_rings_fences(uint32_t *a, uint32_t *b,
                                                           uint32_t *c, uint32_t *d) {
    (void)a;
    (void)b;
    (void)c;
    (void)d;
    return false;
}

__attribute__((weak)) bool native_adreno_fences(uint32_t *submitted, uint32_t *retired) {
    (void)submitted;
    (void)retired;
    return false;
}

__attribute__((weak)) bool native_adreno_fences_detail(uint32_t *a, uint32_t *b, uint32_t *c) {
    (void)a;
    (void)b;
    (void)c;
    return false;
}

__attribute__((weak)) bool native_adreno_surface_fence(uint64_t a, uint64_t b, uint64_t c, void *info) {
    (void)a;
    (void)b;
    (void)c;
    (void)info;
    return false;
}

__attribute__((weak)) void native_adreno_register_display_wake(void (*cb)(void *), void *ctx) {
    (void)cb;
    (void)ctx;
}

__attribute__((weak)) void native_adreno_arm_display_watch(uint32_t a, uint32_t b, uint32_t c, bool d) {
    (void)a;
    (void)b;
    (void)c;
    (void)d;
}

__attribute__((weak)) void native_adreno_disarm_display_watch(void) {}

__attribute__((weak)) bool native_adreno_ring_done_lockfree(uint32_t ring_done[2], uint32_t *epoch) {
    (void)ring_done;
    (void)epoch;
    return false;
}

__attribute__((weak)) void native_adreno_scanout_released(void) {}

__attribute__((weak)) bool native_dpu_ubwc_ready(void) {
    return false;
}

__attribute__((weak)) void native_dpu_set_scanout_slot(unsigned slot, uint64_t physical) {
    (void)slot;
    (void)physical;
}

__attribute__((weak)) bool native_dpu_retain_ubwc_companion(uint64_t a, void **out,
                                                            uint32_t *b, uint32_t *c,
                                                            uint32_t *d, uint32_t *e) {
    (void)a;
    (void)out;
    (void)b;
    (void)c;
    (void)d;
    (void)e;
    return false;
}

__attribute__((weak)) bool native_dpu_ubwc_companion_matches(uint64_t a, const void *b, bool c) {
    (void)a;
    (void)b;
    (void)c;
    return false;
}

__attribute__((weak)) int native_gpu_trace_enabled(void) {
    return 0;
}

__attribute__((weak)) void native_gpu_trace_record(uint32_t event, uint32_t pid,
                                                   const uint64_t *values, uint32_t count) {
    (void)event;
    (void)pid;
    (void)values;
    (void)count;
}

__attribute__((weak)) uint32_t native_ufs_dpu_map(unsigned slot, const uint64_t *pages, unsigned count) {
    (void)slot;
    (void)pages;
    (void)count;
    return 0;
}

__attribute__((weak)) volatile uint32_t native_ufs_dpu_state = 0;

__attribute__((weak)) void sheng_display_standby_notify(bool off) {
    (void)off;
}

__attribute__((weak)) void sheng_display_standby_wait_awake(void) {}

__attribute__((weak)) void sheng_dpu_vblank_arm(bool enable) {
    (void)enable;
}

__attribute__((weak)) uint64_t sheng_dpu_vblank_last_abs(void) {
    return 0;
}

__attribute__((weak)) int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) {
    (void)cb;
    (void)ctx;
    return -1;
}

__attribute__((weak)) void sheng_gpu_note_display_wait(void) {}
