/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Minimal boot-progress stubs for macOS 27.3 (26C5035r) on Jetson AGX Orin 64G. */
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
