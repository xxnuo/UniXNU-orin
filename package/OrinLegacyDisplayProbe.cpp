// SPDX-License-Identifier: BSD-2-Clause-Patent
// Mainline GopFramebuffer (NativeLegacyDisplay + NativeGOPPresenter) probe for
// Jetson AGX Orin 64G (macos-27.3-26C5035r), aligned with UniXNU-sheng/package/LegacyDisplayProbe.cpp.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSerialize.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>

#include "OrinDisplayVblank.h"

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");
extern "C" IOService *native_gop_presenter_create(void);
extern "C" bool native_gop_gpu_offer(IOService *, void *display, IOMemoryDescriptor *,
                                     uint64_t stride, uint32_t width, uint32_t height, uint32_t format);
extern "C" void native_gop_presenter_set_source(IOService *presenter, IOService *nub);
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern "C" int boot_progress_prepare_scanout(void) __attribute__((weak_import));
extern "C" void boot_progress_cancel_scanout(void) __attribute__((weak_import));
extern "C" void boot_progress_stage(const char *) __attribute__((weak_import));
extern "C" int boot_progress_pulse_anchor(uintptr_t, uint64_t, unsigned, unsigned, unsigned) __attribute__((weak_import));
extern "C" const unsigned native_legacy_request_layout[6] __attribute__((weak_import));
extern "C" volatile uint32_t native_legacy_formats[10] __attribute__((weak_import));
extern "C" void native_keystore_probe(void);
extern "C" void orin_ethernet_probe(void);
extern "C" void orin_platform_misc_start(void);
extern "C" void orin_hda_audio_probe(void);
extern "C" void orin_usb_xhci_probe(void);
extern "C" void orin_wifi_probe(void);
extern "C" void orin_bluetooth_host_probe(void);
extern "C" void orin_video_boot_start(void);
#if defined(XNU_ORIN_NVIDIA_GPU) && XNU_ORIN_NVIDIA_GPU
extern "C" void nvidia_gpu_probe(void);
#endif

static IOService *pendingLegacyDisplay;
extern "C" {
IOService *orin_active_gop_presenter;
IOService *orin_active_gop_nub;
IOService *orin_active_legacy_display;
volatile uint64_t native_legacy_vsync_events[6];
volatile unsigned native_legacy_vsync_hz;
NativeDpuBackendOps gOrinDpuBackendOps = {};
}

extern "C" void orin_configure_dpu_backend_v2(void *ctx, bool multiLayerActive,
                                              uint32_t maxLayers, bool hwCursorReady) {
    __builtin_memset(&gOrinDpuBackendOps, 0, sizeof(gOrinDpuBackendOps));
    gOrinDpuBackendOps.abiVersion = native_dpu::kBackendAbiVersionV2;
    gOrinDpuBackendOps.structSize = static_cast<uint32_t>(sizeof(NativeDpuBackendOps));
    gOrinDpuBackendOps.context    = ctx;
    uint64_t caps = native_dpu::kCapNoLegacyMdp |
                    native_dpu::kCapFastFlip |
                    (hwCursorReady ? native_dpu::kCapHwCursor : 0ULL);
    if (multiLayerActive && maxLayers >= 2U) {
        caps |= native_dpu::kCapMultiLayer |
                native_dpu::kCapDefaultMultiLayer |
                native_dpu::kCapQseed4 |
                native_dpu::kCapYuvNv12P010 |
                native_dpu::kCap10BitL10r |
                native_dpu::kCapFp16Rgha;
        gOrinDpuBackendOps.name             = "Tegra234-NVDisplay-MultiLayer";
        gOrinDpuBackendOps.internalSlotMask = native_dpu::kMaxAllowedSlotMask; // 0x0FFF (12 slots)
        gOrinDpuBackendOps.defaultMaxLayers = (maxLayers <= native_dpu::kMaxLayers)
                                                ? maxLayers : native_dpu::kMaxLayers;
    } else {
        gOrinDpuBackendOps.name             = "Tegra234-NVDisplay-Win0";
        gOrinDpuBackendOps.internalSlotMask = native_dpu::kDefaultSlotMask1Layer; // 0x000F
        gOrinDpuBackendOps.defaultMaxLayers = 1U;
    }
    gOrinDpuBackendOps.capabilities = caps;
}
static IOService *gpuHandoffPresenter;
static IOMemoryMap *diagnosticAnchorMapping;
static IORegistryEntry *unitScaleChosen;
static bool unitScaleAdded, unitRotationAdded;

static void finishUnitScalePolicy(bool keep) {
    if (unitScaleChosen && !keep) {
        if (unitScaleAdded) unitScaleChosen->removeProperty("display-scale");
        if (unitRotationAdded) unitScaleChosen->removeProperty("display-rotation");
    }
    OSSafeReleaseNULL(unitScaleChosen);
    unitScaleAdded = false;
    unitRotationAdded = false;
}

static bool publishOrMatchWord(IORegistryEntry *entry, const char *key, uint32_t value, bool &added) {
    OSObject *previous = entry->getProperty(key);
    if (previous) {
        OSData *data = OSDynamicCast(OSData, previous);
        uint32_t word = 0;
        if (!data || data->getLength() != sizeof(word)) return false;
        memcpy(&word, data->getBytesNoCopy(), sizeof(word));
        return word == value;
    }
    OSData *data = OSData::withBytes(&value, sizeof(value));
    const bool result = data && entry->setProperty(key, data);
    OSSafeReleaseNULL(data);
    added = result;
    return result;
}

static uint64_t probeNowUs(void) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000u;
}

extern "C" {
volatile uint32_t native_legacy_stage;
volatile int native_legacy_meta_status = -1;
volatile uint32_t native_legacy_init_result, native_legacy_start_result, native_legacy_probe_match;
volatile uint32_t native_legacy_parent_match, native_legacy_object_size, native_legacy_released;
volatile uint64_t native_legacy_object, native_legacy_nub, native_legacy_workloop;
volatile uint32_t native_legacy_guard_slot;
volatile uint64_t native_legacy_guard_object, native_legacy_guard_caller;
volatile int native_legacy_surface_status = -1;
volatile uint32_t native_legacy_surface_found;
volatile uint64_t native_legacy_video_base, native_legacy_video_bytes;
volatile uint64_t native_legacy_gop_map, native_legacy_gop_virtual, native_legacy_gop_physical, native_legacy_gop_bytes;
volatile uint32_t native_legacy_gop_width, native_legacy_gop_height;
volatile uint32_t native_legacy_registration_calls, native_legacy_properties_length;
volatile uint32_t native_legacy_dt_attached;
volatile int native_legacy_unit_scale_status = -1;
volatile uint32_t native_legacy_unit_scale_calls, native_legacy_chosen_scale, native_legacy_chosen_rotation;
volatile uint32_t native_legacy_pm_stage, native_legacy_pm_calls, native_legacy_pm_callbacks, native_legacy_pm_ordinal;
volatile int native_legacy_pm_status = -1;
volatile uint32_t native_legacy_swap_validation_calls, native_legacy_swap_validation_result, native_legacy_swap_validation_reason;
volatile uint64_t native_legacy_swap_request, native_legacy_swap_surface;
volatile uint32_t native_legacy_transfer_calls;
volatile int native_legacy_transfer_status = -1;
volatile uint64_t native_legacy_transfer_bytes, native_legacy_transfer_request;
volatile uint32_t native_legacy_retirement_calls, native_legacy_retired_generation, native_legacy_presented_generation, native_legacy_retired_frames;
volatile uint64_t native_legacy_retired_current, native_legacy_retired_pending;
char native_legacy_properties[4096];
volatile uint32_t native_legacy_client_calls, native_legacy_client_type;
volatile int native_legacy_client_pid, native_legacy_client_status = -1;
volatile uint64_t native_legacy_client_task, native_legacy_client_object;
char native_legacy_client_class[64];
volatile uint32_t native_legacy_gpu_fallbacks, native_legacy_gpu_last_status;
volatile uint32_t native_legacy_prepare_calls, native_legacy_prepare_reason, native_legacy_prepare_attempts;
volatile uint32_t native_legacy_prepare_failures, native_legacy_prepare_retried, native_legacy_prepare_max_attempts;
volatile uint64_t native_legacy_prepare_wait_us;
volatile uint32_t native_legacy_swap_accepted_count, native_legacy_swap_rejected_count, native_legacy_rej_reason;
volatile uint64_t native_legacy_rej_surfaces[4];
volatile uint32_t native_legacy_rej_state[3], native_legacy_rej_options[3], native_legacy_rej_size[2], native_legacy_rej_rects[2][4];
char native_legacy_rej_class[32];
volatile uint64_t native_legacy_rej_surface[7];
volatile uint32_t native_legacy_frame_count;
volatile uint32_t native_legacy_present_count;
volatile uint32_t native_legacy_lit_seen;
volatile uint32_t native_legacy_frame_kind[32];
volatile uint32_t native_legacy_frame_time[32];
volatile uint64_t native_legacy_frame_stats[32][5];
static uint64_t frameEpoch;
volatile uint32_t native_legacy_frame_colors[8][4];
volatile uint64_t native_legacy_frame_color_counts[8][4], native_legacy_frame_color_other[8];
volatile uint64_t native_legacy_copy_n, native_legacy_copy_last, native_legacy_copy_max, native_legacy_copy_sum;
volatile uint64_t native_legacy_copy_bytes_last, native_legacy_copy_bytes_sum;
uint64_t *native_legacy_vsync_ring;
volatile uint32_t native_legacy_vsync_count;

bool native_legacy_prepare_scanout(void) {
    native_legacy_prepare_calls = native_legacy_prepare_calls + 1;
    native_legacy_prepare_reason = 0;
    native_legacy_prepare_attempts = 0;
    if (!boot_progress_prepare_scanout) return true;
    if (ml_at_interrupt_context()) { native_legacy_prepare_reason = 1; return false; }
    if (!ml_get_interrupts_enabled()) { native_legacy_prepare_reason = 2; return false; }
    const uint64_t began = probeNowUs();
    for (unsigned attempt = 0; attempt < 100u; ++attempt) {
        native_legacy_prepare_attempts = attempt + 1u;
        if (boot_progress_prepare_scanout()) {
            if (attempt) {
                native_legacy_prepare_retried = native_legacy_prepare_retried + 1;
                native_legacy_prepare_wait_us = native_legacy_prepare_wait_us + (probeNowUs() - began);
                if (attempt + 1u > native_legacy_prepare_max_attempts) {
                    native_legacy_prepare_max_attempts = attempt + 1u;
                }
            }
            return true;
        }
        IOSleep(1);
    }
    native_legacy_prepare_failures = native_legacy_prepare_failures + 1;
    native_legacy_prepare_wait_us = native_legacy_prepare_wait_us + (probeNowUs() - began);
    native_legacy_prepare_reason = 3;
    if (boot_progress_cancel_scanout) boot_progress_cancel_scanout();
    return false;
}

__attribute__((noinline)) void native_legacy_display_checkpoint(void) {
    __asm__ volatile("" ::: "memory");
    if (native_legacy_stage == 10u) return;
    IOLog("NativeLegacyDisplay: not published: stage %u meta %d init %u surface %d/%u probe %u start %u dt %u scale %d\n",
          native_legacy_stage, native_legacy_meta_status, native_legacy_init_result, native_legacy_surface_status,
          native_legacy_surface_found, native_legacy_probe_match, native_legacy_start_result, native_legacy_dt_attached,
          native_legacy_unit_scale_status);
}

void native_legacy_pm_observed(unsigned stage, IOReturn status, unsigned long ordinal) {
    native_legacy_pm_stage = stage;
    native_legacy_pm_status = status;
    native_legacy_pm_ordinal = static_cast<uint32_t>(ordinal);
    native_legacy_pm_calls = native_legacy_pm_calls + 1;
    if (stage == 3u) native_legacy_pm_callbacks = native_legacy_pm_callbacks + 1;
}

void native_legacy_surface_rejected(uint64_t width, uint64_t height, uint32_t format, uint32_t planes,
                                    uint64_t stride, uint64_t allocation, uint64_t bytes) {
    native_legacy_rej_surface[0] = width;
    native_legacy_rej_surface[1] = height;
    native_legacy_rej_surface[2] = format;
    native_legacy_rej_surface[3] = planes;
    native_legacy_rej_surface[4] = stride;
    native_legacy_rej_surface[5] = allocation;
    native_legacy_rej_surface[6] = bytes;
}

static void recordRejectedSwap(unsigned reason, const void *request, const void *surface) {
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(request);
    if (!bytes) return;
    static const unsigned fallbackLayout[6] = {17, 81, 792, 804, 816, 2624};
    const unsigned *layout = &native_legacy_request_layout ? native_legacy_request_layout : fallbackLayout;
    native_legacy_rej_reason = reason;
    uint64_t surfaces[4] = {};
    memcpy(surfaces, bytes + layout[5], sizeof(surfaces));
    for (unsigned i = 0; i < 4; ++i) native_legacy_rej_surfaces[i] = surfaces[i];
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t a = 0, b = 0;
        memcpy(&a, bytes + layout[2] + 4 * i, 4);
        memcpy(&b, bytes + layout[3] + 4 * i, 4);
        native_legacy_rej_state[i] = a;
        native_legacy_rej_options[i] = b;
    }
    uint32_t w = 0, h = 0;
    memcpy(&w, bytes + layout[4], 4);
    memcpy(&h, bytes + layout[4] + 4, 4);
    native_legacy_rej_size[0] = w;
    native_legacy_rej_size[1] = h;
    const unsigned rectOffsets[2] = {layout[0], layout[1]};
    for (unsigned r = 0; r < 2; ++r) {
        uint32_t rect[4] = {};
        memcpy(rect, bytes + rectOffsets[r], sizeof(rect));
        for (unsigned i = 0; i < 4; ++i) native_legacy_rej_rects[r][i] = rect[i];
    }
    char name[32] = {};
    if (surface) {
        const OSObject *object = reinterpret_cast<const OSObject *>(surface);
        const OSMetaClass *meta = object->getMetaClass();
        const char *cls = meta ? meta->getClassName() : nullptr;
        if (cls) strlcpy(name, cls, sizeof(name));
    }
    memcpy(native_legacy_rej_class, name, sizeof(name));
}

static bool orin_fb_debug_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned v = 0;
        cached = (PE_parse_boot_argn("nvidia-gpu-debug", &v, sizeof(v)) && v == 1u) ? 1 : 0;
    }
    return cached == 1;
}

static bool orin_fb_dump_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned v = 0;
        cached = (PE_parse_boot_argn("orin-fb-dump", &v, sizeof(v)) && v == 1u) ? 1 : 0;
    }
    return cached == 1;
}

static bool orin_fb_perf_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned v = 0;
        cached = (PE_parse_boot_argn("orin-fb-perf", &v, sizeof(v)) && v == 1u) ? 1 : 0;
    }
    return cached == 1;
}

static bool orin_fb_gpu_verify_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned v = 0;
        cached = (PE_parse_boot_argn("fb-gpu-verify", &v, sizeof(v)) && v == 1u) ? 1 : 0;
    }
    return cached == 1;
}

// Opt-in fb-gpu=1 CPU readback self-diagnosis (fb-gpu-verify=1, first 4 CE presents):
// compares sampled pixels in the live scanout buffer (0x1035E00000) against the source
// IOSurface to separate GMMU/DRAM write failures from NVDisplay scanout stale reads.
static constexpr uint32_t kNgpBgrx8888 = 1u; // matches NativeGOPWire.h
static constexpr uint32_t kFbGpuVerifyMaxFrames = 4u;
struct FbGpuVerifyState {
    IOMemoryDescriptor *srcDesc;
    uint64_t stride;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t doneCount;
    bool pending;
};
static FbGpuVerifyState gFbGpuVerify;

static void orin_fb_gpu_verify_capture(IOMemoryDescriptor *memory, uint64_t stride,
                                       uint32_t width, uint32_t height, uint32_t format) {
    if (!orin_fb_gpu_verify_enabled() || !memory) return;
    if (__atomic_load_n(&gFbGpuVerify.doneCount, __ATOMIC_RELAXED) >= kFbGpuVerifyMaxFrames) return;
    IOMemoryDescriptor *old = __atomic_exchange_n(&gFbGpuVerify.srcDesc, nullptr, __ATOMIC_ACQ_REL);
    OSSafeReleaseNULL(old);
    memory->retain();
    gFbGpuVerify.stride = stride;
    gFbGpuVerify.width = width;
    gFbGpuVerify.height = height;
    gFbGpuVerify.format = format;
    __atomic_store_n(&gFbGpuVerify.pending, true, __ATOMIC_RELEASE);
    __atomic_store_n(&gFbGpuVerify.srcDesc, memory, __ATOMIC_RELEASE);
}

static void orin_fb_gpu_verify_check(void) {
    if (!orin_fb_gpu_verify_enabled()) return;
    if (!__atomic_exchange_n(&gFbGpuVerify.pending, false, __ATOMIC_ACQ_REL)) return;
    IOMemoryDescriptor *desc = __atomic_exchange_n(&gFbGpuVerify.srcDesc, nullptr, __ATOMIC_ACQ_REL);
    if (!desc) return;
    const uint32_t idx = __atomic_fetch_add(&gFbGpuVerify.doneCount, 1u, __ATOMIC_RELAXED) + 1u;
    const uintptr_t fbVirt = static_cast<uintptr_t>(native_legacy_gop_virtual);
    const uint64_t fbPhys = native_legacy_gop_physical;
    const uint64_t fbLen = native_legacy_gop_bytes;
    const uint32_t w = gFbGpuVerify.width;
    const uint32_t h = gFbGpuVerify.height;
    const uint64_t srcStride = gFbGpuVerify.stride;
    const uint32_t fmt = gFbGpuVerify.format;
    PE_Video video = {};
    const uint64_t fbStride = (!PE_current_console(&video) && video.v_rowBytes >= static_cast<uint64_t>(w) * 4u)
        ? video.v_rowBytes : 0ULL;
    if (!fbVirt || !fbLen || !fbStride || !w || !h) {
        printf("fb-gpu-verify #%u: skipped (fbVirt=0x%llx fbPhys=0x%llx len=%llu rb=%llu %ux%u fmt=%u)\n",
               idx, static_cast<unsigned long long>(fbVirt), static_cast<unsigned long long>(fbPhys),
               static_cast<unsigned long long>(fbLen), static_cast<unsigned long long>(fbStride),
               w, h, fmt);
        desc->release();
        return;
    }
    const uint64_t srcNeed = (h > 0u && srcStride >= static_cast<uint64_t>(w) * 4u)
        ? (static_cast<uint64_t>(h - 1u) * srcStride + static_cast<uint64_t>(w) * 4u) : 0ULL;
    IOMemoryMap *srcMap = (srcNeed > 0ULL) ? desc->map(kIOMapAnywhere | kIOMapReadOnly | kIOMapCopybackCache) : nullptr;
    if (!srcMap || !srcMap->getVirtualAddress() || srcMap->getLength() < srcNeed) {
        printf("fb-gpu-verify #%u: src map failed (len=%llu need=%llu fmt=%u)\n",
               idx, static_cast<unsigned long long>(srcMap ? srcMap->getLength() : 0ULL),
               static_cast<unsigned long long>(srcNeed), fmt);
        OSSafeReleaseNULL(srcMap);
        desc->release();
        return;
    }
    const uintptr_t srcBase = srcMap->getVirtualAddress();
    uint32_t total = 0u, match = 0u, fbZero = 0u, srcNonZero = 0u, logged = 0u;
    uint32_t sampleX[4] = {}, sampleY[4] = {}, sampleSrc[4] = {}, sampleFb[4] = {};
    for (uint32_t gy = 0u; gy < 4u; ++gy) {
        const uint32_t py = ((2u * gy + 1u) * h) / 8u;
        for (uint32_t gx = 0u; gx < 4u; ++gx) {
            const uint32_t px = ((2u * gx + 1u) * w) / 8u;
            const uint64_t fbOff = static_cast<uint64_t>(py) * fbStride + static_cast<uint64_t>(px) * 4u;
            if (fbOff + 4u > fbLen) continue;
            // Use XNU flush_dcache64 on only the sampled 64-byte cachelines (safe on RO maps).
            const uintptr_t fbAddr = fbVirt + static_cast<uintptr_t>(fbOff);
            const uintptr_t fbLine = fbAddr & ~static_cast<uintptr_t>(63u);
            flush_dcache64(static_cast<addr64_t>(fbLine), 64u, 0);
            const uint32_t fbPx = *reinterpret_cast<const volatile uint32_t *>(fbAddr) & 0x00FFFFFFu;
            if (fbPx == 0u) ++fbZero;
            uint32_t srcPx = 0u;
            if (fmt == kNgpBgrx8888) {
                const uint64_t srcOff = static_cast<uint64_t>(py) * srcStride + static_cast<uint64_t>(px) * 4u;
                const uintptr_t srcAddr = srcBase + static_cast<uintptr_t>(srcOff);
                const uintptr_t srcLine = srcAddr & ~static_cast<uintptr_t>(63u);
                flush_dcache64(static_cast<addr64_t>(srcLine), 64u, 0);
                srcPx = *reinterpret_cast<const volatile uint32_t *>(srcAddr) & 0x00FFFFFFu;
                if (srcPx != 0u) ++srcNonZero;
                if (srcPx == fbPx) ++match;
            }
            if (logged < 4u && (srcPx != fbPx || (gx == 1u && gy == 1u))) {
                sampleX[logged] = px; sampleY[logged] = py;
                sampleSrc[logged] = srcPx; sampleFb[logged] = fbPx;
                ++logged;
            }
            ++total;
        }
    }
    const char *verdict = (fmt != kNgpBgrx8888) ? "non-bgra"
        : (match == total ? "DRAM-OK(NVDisplay-stale?)" : (fbZero == total && srcNonZero > 0u ? "DRAM-ZERO(CE/GMMU-miss)" : "DRAM-MISMATCH"));
    printf("fb-gpu-verify #%u: pa=0x%llx fmt=%u %s match=%u/%u srcNZ=%u fbZ=%u s0=(%u,%u:s=0x%06x/f=0x%06x) s1=(%u,%u:s=0x%06x/f=0x%06x) s2=(%u,%u:s=0x%06x/f=0x%06x) s3=(%u,%u:s=0x%06x/f=0x%06x)\n",
           idx, static_cast<unsigned long long>(fbPhys), fmt, verdict,
           match, total, srcNonZero, fbZero,
           sampleX[0], sampleY[0], sampleSrc[0], sampleFb[0],
           sampleX[1], sampleY[1], sampleSrc[1], sampleFb[1],
           sampleX[2], sampleY[2], sampleSrc[2], sampleFb[2],
           sampleX[3], sampleY[3], sampleSrc[3], sampleFb[3]);
    srcMap->release();
    desc->release();
}

static void orin_fb_log_copy_stats(const char *tag) {
    const uint64_t n = native_legacy_copy_n;
    if (!n) return;
    uint64_t freq = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    const uint64_t sumTicks = native_legacy_copy_sum;
    const uint64_t maxTicks = native_legacy_copy_max;
    const uint64_t lastTicks = native_legacy_copy_last;
    const uint64_t totalBytes = native_legacy_copy_bytes_sum;
    const uint64_t avgUs = freq ? (sumTicks / n) * 1000000ULL / freq : 0ULL;
    const uint64_t maxUs = freq ? maxTicks * 1000000ULL / freq : 0ULL;
    const uint64_t lastUs = freq ? lastTicks * 1000000ULL / freq : 0ULL;
    const uint64_t mbps = (freq && sumTicks)
        ? (totalBytes / (1024ULL * 1024ULL)) * freq / sumTicks
        : 0ULL;
    printf("orin-fb-perf[%s]: n=%llu avg=%lluus max=%lluus last=%lluus bytes=%llu bw=%lluMiB/s presents=%u rej=%u gpu_fb=%u/%d vsync=%llu@%uHz hwvb(mode=%u irq=%llu dpca=%llu)\n",
           tag,
           static_cast<unsigned long long>(n),
           static_cast<unsigned long long>(avgUs),
           static_cast<unsigned long long>(maxUs),
           static_cast<unsigned long long>(lastUs),
           static_cast<unsigned long long>(totalBytes),
           static_cast<unsigned long long>(mbps),
           static_cast<unsigned>(native_legacy_present_count),
           static_cast<unsigned>(native_legacy_swap_rejected_count),
           static_cast<unsigned>(native_legacy_gpu_fallbacks),
           static_cast<int>(native_legacy_gpu_last_status),
           static_cast<unsigned long long>(native_legacy_vsync_events[1]),
           static_cast<unsigned>(native_legacy_vsync_hz),
           static_cast<unsigned>(orin_disp_vblank_mode),
           static_cast<unsigned long long>(orin_disp_vblank_irqs),
           static_cast<unsigned long long>(orin_disp_vblank_dpca_ticks));
}

static volatile uint32_t gFbDumpStarted;
static volatile uint64_t gFbDumpMaxLit;
static uint32_t gFbDumpWidth, gFbDumpHeight;
static uint64_t gFbDumpRowBytes;

static void orin_fb_b64_emit(const uint8_t *src, size_t len, char *out, size_t cap) {
    static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < len && o + 5u < cap; i += 3u) {
        const uint32_t a = src[i];
        const uint32_t b = (i + 1u < len) ? src[i + 1u] : 0u;
        const uint32_t c = (i + 2u < len) ? src[i + 2u] : 0u;
        const uint32_t t = (a << 16) | (b << 8) | c;
        out[o++] = kB64[(t >> 18) & 63u];
        out[o++] = kB64[(t >> 12) & 63u];
        out[o++] = (i + 1u < len) ? kB64[(t >> 6) & 63u] : '=';
        out[o++] = (i + 2u < len) ? kB64[t & 63u] : '=';
    }
    out[o] = '\0';
}

static size_t orin_fb_pack_row_rgb888_rle(const uint8_t *rgb, uint32_t w, uint8_t *out, size_t cap) {
    // 4-byte RGB888 run: [run_minus_1 (u8, 0..255), R, G, B].
    size_t o = 0;
    uint32_t i = 0;
    while (i < w) {
        if (o + 4u > cap) return cap + 1u;
        const uint8_t r = rgb[i * 3u + 0u];
        const uint8_t g = rgb[i * 3u + 1u];
        const uint8_t b = rgb[i * 3u + 2u];
        uint32_t run = 1u;
        while (i + run < w && run < 256u &&
               rgb[(i + run) * 3u + 0u] == r &&
               rgb[(i + run) * 3u + 1u] == g &&
               rgb[(i + run) * 3u + 2u] == b) {
            ++run;
        }
        out[o++] = static_cast<uint8_t>(run - 1u);
        out[o++] = r;
        out[o++] = g;
        out[o++] = b;
        i += run;
    }
    return o;
}

static void orin_fb_dump_region(const char *tag,
                                const volatile uint8_t *fb,
                                uint64_t fbLen,
                                uint64_t rowBytes,
                                uint32_t fbW,
                                uint32_t fbH,
                                uint32_t ox,
                                uint32_t oy,
                                uint32_t outW,
                                uint32_t outH,
                                uint32_t scale) {
    uint8_t rgb[512u * 3u];
    uint8_t rle[512u * 3u];
    char b64[200];
    if (outW > 512u || !scale) return;
    printf("ORIN-FB-BEGIN %s %u %u\n", tag, outW, outH);
    const size_t rawLen = static_cast<size_t>(outW) * 3u;
    for (uint32_t y = 0; y < outH; ++y) {
        for (uint32_t x = 0; x < outW; ++x) {
            uint32_t rs = 0, gs = 0, bs = 0, cnt = 0;
            for (uint32_t sy = 0; sy < scale; ++sy) {
                const uint32_t py = oy + y * scale + sy;
                if (py >= fbH) continue;
                const uint64_t rowOff = static_cast<uint64_t>(py) * rowBytes;
                if (rowOff + static_cast<uint64_t>(fbW) * 4u > fbLen) continue;
                const volatile uint32_t *inRow = reinterpret_cast<const volatile uint32_t *>(fb + rowOff);
                for (uint32_t sx = 0; sx < scale; ++sx) {
                    const uint32_t px = ox + x * scale + sx;
                    if (px >= fbW) continue;
                    const uint32_t p = inRow[px];
                    bs += (p & 0xFFu);
                    gs += ((p >> 8) & 0xFFu);
                    rs += ((p >> 16) & 0xFFu);
                    ++cnt;
                }
            }
            rgb[x * 3u + 0u] = cnt ? static_cast<uint8_t>(rs / cnt) : 0u;
            rgb[x * 3u + 1u] = cnt ? static_cast<uint8_t>(gs / cnt) : 0u;
            rgb[x * 3u + 2u] = cnt ? static_cast<uint8_t>(bs / cnt) : 0u;
        }
        const size_t rlen = orin_fb_pack_row_rgb888_rle(rgb, outW, rle, rawLen - 1u);
        const bool useRle = (rlen < rawLen);
        const uint8_t *payload = useRle ? rle : rgb;
        const size_t plen = useRle ? rlen : rawLen;
        const unsigned mode = useRle ? 1u : 0u;
        size_t pos = 0;
        uint32_t chunk = 0;
        while (pos < plen) {
            size_t take = plen - pos;
            if (take > 90u) take = 90u; // 120 base64 chars per UART line
            orin_fb_b64_emit(payload + pos, take, b64, sizeof(b64));
            printf("ORIN-FB-ROW %s %u %u %u %s\n", tag, y, mode, chunk++, b64);
            pos += take;
        }
        if ((y & 3u) == 3u) IOSleep(2);
    }
    printf("ORIN-FB-END %s\n", tag);
}

static void orin_fb_dump_worker(void *, wait_result_t) {
    // Wait for WindowServer desktop (present count >= 65) and >= 20% non-black,
    // or both MenuBar (y=24) and Dock (y=h-36) rows lit after 45s (up to 75s total).
    for (uint32_t s = 0; s < 75u; ++s) {
        const uintptr_t virt = static_cast<uintptr_t>(native_legacy_gop_virtual);
        const uint64_t fbLen = native_legacy_gop_bytes;
        const uint32_t w = gFbDumpWidth;
        const uint32_t h = gFbDumpHeight;
        const uint64_t rb = gFbDumpRowBytes;
        const uint32_t presents = static_cast<uint32_t>(native_legacy_present_count);
        if (presents >= 65u && virt && fbLen && w >= 16u && h >= 48u && rb >= static_cast<uint64_t>(w) * 4u) {
            const volatile uint8_t *fb = reinterpret_cast<const volatile uint8_t *>(virt);
            uint32_t total = 0, nonBlack = 0;
            for (uint32_t gy = 0; gy < 16u; ++gy) {
                const uint32_t py = (gy * h) / 16u;
                const uint64_t rowOff = static_cast<uint64_t>(py) * rb;
                if (rowOff + static_cast<uint64_t>(w) * 4u > fbLen) continue;
                const volatile uint32_t *inRow = reinterpret_cast<const volatile uint32_t *>(fb + rowOff);
                for (uint32_t gx = 0; gx < 16u; ++gx) {
                    const uint32_t px = (gx * w) / 16u;
                    ++total;
                    if ((inRow[px] & 0x00FFFFFFu) != 0u) ++nonBlack;
                }
            }
            if (total > 0u && nonBlack * 5u >= total) break;
            if (s >= 45u) {
                bool menuLit = false, dockLit = false;
                const uint64_t mbOff = 24ULL * rb;
                const uint64_t dkOff = static_cast<uint64_t>(h - 36u) * rb;
                if (mbOff + static_cast<uint64_t>(w) * 4u <= fbLen) {
                    const volatile uint32_t *mbRow = reinterpret_cast<const volatile uint32_t *>(fb + mbOff);
                    for (uint32_t px = 0; px < w; px += 8u) {
                        if ((mbRow[px] & 0x00FFFFFFu) != 0u) { menuLit = true; break; }
                    }
                }
                if (dkOff + static_cast<uint64_t>(w) * 4u <= fbLen) {
                    const volatile uint32_t *dkRow = reinterpret_cast<const volatile uint32_t *>(fb + dkOff);
                    for (uint32_t px = 0; px < w; px += 8u) {
                        if ((dkRow[px] & 0x00FFFFFFu) != 0u) { dockLit = true; break; }
                    }
                }
                if (menuLit && dockLit) break;
            }
        }
        IOSleep(1000);
    }
    // Give WallpaperAgent / iconservicesagent / Dock slide-up / ControlCenter 12s to settle.
    IOSleep(12000);
    const uintptr_t virt = static_cast<uintptr_t>(native_legacy_gop_virtual);
    const uint64_t fbLen = native_legacy_gop_bytes;
    const uint32_t w = gFbDumpWidth;
    const uint32_t h = gFbDumpHeight;
    const uint64_t rb = gFbDumpRowBytes;
    if (!virt || !fbLen || !w || !h || !rb) {
        printf("ORIN-FB-ABORT virt=0x%llx len=%llu %ux%u rb=%llu\n",
                static_cast<unsigned long long>(virt), fbLen, w, h, rb);
        return;
    }
    const volatile uint8_t *fb = reinterpret_cast<const volatile uint8_t *>(virt);
    printf("ORIN-FB-CAPTURE %ux%u rb=%llu presents=%u max_lit=%llu\n",
            w, h, rb, static_cast<unsigned>(native_legacy_present_count), gFbDumpMaxLit);
    orin_fb_log_copy_stats("dump");
    // 1. Full desktop downsampled 8x8 (1920x1080 -> 240x135, lossless RGB888).
    orin_fb_dump_region("FULL", fb, fbLen, rb, w, h, 0u, 0u,
                        (w >= 8u) ? (w / 8u) : w, (h >= 8u) ? (h / 8u) : h, (w >= 8u) ? 8u : 1u);
    // 2. 1:1 Menu bar crop (top-left 320x44).
    orin_fb_dump_region("MENUBAR", fb, fbLen, rb, w, h, 0u, 0u,
                        (w >= 320u) ? 320u : w, (h >= 44u) ? 44u : h, 1u);
    // 3. 1:1 Dock crop (bottom-center 440x88).
    const uint32_t dw = (w >= 440u) ? 440u : w;
    const uint32_t dh = (h >= 88u) ? 88u : h;
    orin_fb_dump_region("DOCK", fb, fbLen, rb, w, h, (w - dw) / 2u, h - dh, dw, dh, 1u);
}

void orin_fb_maybe_start_dump(uint64_t litPixels, uint32_t width, uint32_t height, uint64_t rowBytes) {
    if (!orin_fb_dump_enabled()) return;
    uint64_t prev = __atomic_load_n(&gFbDumpMaxLit, __ATOMIC_RELAXED);
    if (litPixels > prev) __atomic_store_n(&gFbDumpMaxLit, litPixels, __ATOMIC_RELAXED);
    if (litPixels == 0ULL) return;
    if (__atomic_exchange_n(&gFbDumpStarted, 1u, __ATOMIC_ACQ_REL) != 0u) return;
    gFbDumpWidth = width;
    gFbDumpHeight = height;
    gFbDumpRowBytes = rowBytes;
    thread_t thr = THREAD_NULL;
    if (kernel_thread_start(orin_fb_dump_worker, nullptr, &thr) == KERN_SUCCESS && thr != THREAD_NULL) {
        thread_deallocate(thr);
    } else {
        printf("ORIN-FB-ABORT thread_start failed\n");
    }
}

void native_legacy_frame_observed(unsigned kind, uint64_t count, uint64_t minx, uint64_t miny,
                                  uint64_t maxx, uint64_t maxy) {
    const uint32_t n = native_legacy_frame_count;
    const uint32_t p = native_legacy_present_count;
    const bool firstLit = (count > 0ULL && !native_legacy_lit_seen);
    if (firstLit) native_legacy_lit_seen = 1u;
    uint64_t now = 0, frequency = 0;
    __asm__ volatile("isb\n\tmrs %0, cntpct_el0" : "=r"(now));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    if (!frameEpoch) frameEpoch = now;
    if (n < 32u) {
        native_legacy_frame_kind[n] = kind;
        native_legacy_frame_time[n] = frequency ? static_cast<uint32_t>((now - frameEpoch) / frequency) : 0u;
        native_legacy_frame_stats[n][0] = count;
        native_legacy_frame_stats[n][1] = minx;
        native_legacy_frame_stats[n][2] = miny;
        native_legacy_frame_stats[n][3] = maxx;
        native_legacy_frame_stats[n][4] = maxy;
    }
    native_legacy_frame_count = n + 1u;
    if (orin_fb_debug_enabled() || (firstLit && orin_fb_dump_enabled())) {
        if (n < 32u || firstLit || (n < 128u && (n & 7u) == 0u)) {
            printf("orin-fb: frame %u (present %u) kind %u: %llu lit pixels in (%llu,%llu)-(%llu,%llu)\n",
                   n, p, kind, count, minx, miny, maxx, maxy);
        }
    }
}

void native_legacy_frame_colors_observed(const uint32_t *colors, const uint64_t *counts, uint64_t other) {
    uint32_t n = native_legacy_frame_count;
    if (!n || n > 8u) return;
    n -= 1u;
    for (unsigned i = 0; i < 4; ++i) {
        native_legacy_frame_colors[n][i] = colors[i];
        native_legacy_frame_color_counts[n][i] = counts[i];
    }
    native_legacy_frame_color_other[n] = other;
}

void native_legacy_swap_stage(unsigned stage) {
    (void)stage;
}

void native_legacy_vsync_observed(unsigned event, unsigned hz) {
    if (event < 6u) native_legacy_vsync_events[event] = native_legacy_vsync_events[event] + 1;
    native_legacy_vsync_hz = hz;
    if (uint64_t *ring = native_legacy_vsync_ring) {
        const uint32_t n = __atomic_fetch_add(&native_legacy_vsync_count, 1u, __ATOMIC_RELAXED);
        ring[n & 65535u] = (mach_absolute_time() << 3) | (event & 7u);
    }
}

void native_legacy_swap_validation_observed(bool accepted, unsigned reason, const void *request, const void *surface) {
    if (accepted) {
        native_legacy_swap_accepted_count = native_legacy_swap_accepted_count + 1;
    } else {
        native_legacy_swap_rejected_count = native_legacy_swap_rejected_count + 1;
        recordRejectedSwap(reason, request, surface);
        if (native_legacy_swap_rejected_count <= 8u) {
            printf("orin-fb: swap rejected #%u reason=%u cls=%s state=(0x%x,0x%x,0x%x) opt=(0x%x,0x%x,0x%x) dims=%ux%u r0=(%u,%u,%u,%u) r1=(%u,%u,%u,%u) surf=(%llux%llu fmt=0x%x pl=%u st=%llu al=%llu dl=%llu) s1=0x%llx\n",
                   native_legacy_swap_rejected_count, reason, native_legacy_rej_class,
                   native_legacy_rej_state[0], native_legacy_rej_state[1], native_legacy_rej_state[2],
                   native_legacy_rej_options[0], native_legacy_rej_options[1], native_legacy_rej_options[2],
                   native_legacy_rej_size[0], native_legacy_rej_size[1],
                   native_legacy_rej_rects[0][0], native_legacy_rej_rects[0][1],
                   native_legacy_rej_rects[0][2], native_legacy_rej_rects[0][3],
                   native_legacy_rej_rects[1][0], native_legacy_rej_rects[1][1],
                   native_legacy_rej_rects[1][2], native_legacy_rej_rects[1][3],
                   native_legacy_rej_surface[0], native_legacy_rej_surface[1],
                   static_cast<unsigned>(native_legacy_rej_surface[2]),
                   static_cast<unsigned>(native_legacy_rej_surface[3]),
                   native_legacy_rej_surface[4], native_legacy_rej_surface[5],
                   native_legacy_rej_surface[6], native_legacy_rej_surfaces[1]);
        }
    }
    native_legacy_swap_validation_calls = native_legacy_swap_validation_calls + 1;
    native_legacy_swap_validation_result = accepted;
    native_legacy_swap_validation_reason = reason;
    native_legacy_swap_request = reinterpret_cast<uintptr_t>(request);
    native_legacy_swap_surface = reinterpret_cast<uintptr_t>(surface);
}

void native_legacy_copy_timing_observed(uint64_t ticks, uint64_t bytes) {
    native_legacy_copy_bytes_last = bytes;
    native_legacy_copy_bytes_sum = native_legacy_copy_bytes_sum + bytes;
    native_legacy_copy_n = native_legacy_copy_n + 1;
    native_legacy_copy_last = ticks;
    native_legacy_copy_sum = native_legacy_copy_sum + ticks;
    if (ticks > native_legacy_copy_max) native_legacy_copy_max = ticks;
    if (orin_fb_debug_enabled() && native_legacy_copy_n <= 32u) {
        uint64_t frequency = 0;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
        printf("orin-fb: copy %u: %llu bytes in %llu us\n",
               static_cast<unsigned>(native_legacy_copy_n), bytes,
               frequency ? ticks * 1000000ULL / frequency : 0ULL);
    } else if (orin_fb_perf_enabled() && (native_legacy_copy_n & 127u) == 0u) {
        orin_fb_log_copy_stats("tick");
    }
}

__attribute__((noinline)) void native_legacy_transfer_observed(IOReturn status, const void *request, uint64_t bytes) {
    const uint32_t n = native_legacy_transfer_calls + 1u;
    native_legacy_transfer_calls = n;
    native_legacy_transfer_status = status;
    native_legacy_transfer_request = reinterpret_cast<uintptr_t>(request);
    native_legacy_transfer_bytes = bytes;
    if (status == kIOReturnSuccess) {
        orin_fb_gpu_verify_check();
    }
    if (orin_disp_vblank_mode != 0u && (n == 1u || n == 60u || n == 300u)) {
        IOLog("orin-disp: runtime xfer#%u presents=%u vsyncEv=(%llu,%llu,%llu,%llu,%llu,%llu)@%uHz hwvb(mode=%u irqs=%llu cb=%llu reg=%u armOn=%u armed=%u flips=%llu mlFlips=%llu yuvFlips=%llu layers=%u noncontig=%llu smmu=%u)\n",
              n,
              static_cast<unsigned>(native_legacy_present_count),
              static_cast<unsigned long long>(native_legacy_vsync_events[0]),
              static_cast<unsigned long long>(native_legacy_vsync_events[1]),
              static_cast<unsigned long long>(native_legacy_vsync_events[2]),
              static_cast<unsigned long long>(native_legacy_vsync_events[3]),
              static_cast<unsigned long long>(native_legacy_vsync_events[4]),
              static_cast<unsigned long long>(native_legacy_vsync_events[5]),
              static_cast<unsigned>(native_legacy_vsync_hz),
              static_cast<unsigned>(orin_disp_vblank_mode),
              static_cast<unsigned long long>(orin_disp_vblank_irqs),
              static_cast<unsigned long long>(orin_disp_vblank_callbacks),
              static_cast<unsigned>(orin_disp_vblank_reg_calls),
              static_cast<unsigned>(orin_disp_vblank_arm_on),
              static_cast<unsigned>(orin_disp_vblank_armed_now),
              static_cast<unsigned long long>(orin_disp_stage2_flips),
              static_cast<unsigned long long>(orin_disp_multilayer_flips),
              static_cast<unsigned long long>(orin_disp_yuv_flips),
              static_cast<unsigned>(orin_disp_active_max_layers),
              static_cast<unsigned long long>(orin_disp_stage2_noncontig),
              static_cast<unsigned>(orin_disp_stage2_smmu));
    }
}

bool native_legacy_gpu_offer(void *display, IOMemoryDescriptor *memory, uint64_t stride,
                             uint32_t width, uint32_t height, uint32_t format) {
    static volatile uint32_t gLoggedSurfGeo = 0u;
    if (orin_disp_vblank_mode != 0u && memory &&
        __atomic_exchange_n(&gLoggedSurfGeo, 1u, __ATOMIC_ACQ_REL) == 0u) {
        const IOByteCount totalLen = memory->getLength();
        uint32_t segCount = 0u;
        uint64_t firstPa = 0ULL;
        IOByteCount firstLen = 0u;
        bool contig = true;
        uint64_t expectedNextPa = 0ULL;
        if (memory->prepare() == kIOReturnSuccess) {
            for (IOByteCount off = 0u; off < totalLen && segCount < 4096u;) {
                IOByteCount segLen = 0u;
                const addr64_t pa = memory->getPhysicalSegment(off, &segLen, kIOMemoryMapperNone);
                if (!pa || !segLen) { contig = false; break; }
                if (segCount == 0u) { firstPa = pa; firstLen = segLen; }
                else if (pa != expectedNextPa) { contig = false; }
                expectedNextPa = pa + segLen;
                off += segLen;
                ++segCount;
            }
            memory->complete();
        }
        IOLog("orin-disp: WindowServer IOSurface geo %ux%u stride=%llu fmt=0x%x len=%llu segs=%u contig=%u pa0=0x%llx seg0=%llu\n",
              width, height, static_cast<unsigned long long>(stride), format,
              static_cast<unsigned long long>(totalLen), segCount, contig ? 1u : 0u,
              static_cast<unsigned long long>(firstPa), static_cast<unsigned long long>(firstLen));
    }
    const bool offered = gpuHandoffPresenter &&
                         native_gop_gpu_offer(gpuHandoffPresenter, display, memory, stride, width, height, format);
    if (offered) {
        orin_fb_gpu_verify_capture(memory, stride, width, height, format);
    }
    return offered;
}

void native_legacy_gpu_fallback_observed(int status) {
    native_legacy_gpu_last_status = static_cast<uint32_t>(status);
    native_legacy_gpu_fallbacks = native_legacy_gpu_fallbacks + 1;
}

__attribute__((noinline)) void native_legacy_retirement_observed(IOService *display) {
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(display);
    uint64_t current = 0, pending = 0;
    uint32_t completed = 0, presented = 0, frames = 0;
    memcpy(&current, bytes + 5472, 8);
    memcpy(&pending, bytes + 5480, 8);
    memcpy(&completed, bytes + 5820, 4);
    memcpy(&presented, bytes + 5824, 4);
    memcpy(&frames, bytes + 252, 4);
    native_legacy_retired_current = current;
    native_legacy_retired_pending = pending;
    native_legacy_retired_generation = completed;
    native_legacy_presented_generation = presented;
    native_legacy_retired_frames = frames;
    native_legacy_retirement_calls = native_legacy_retirement_calls + 1;
}

void native_legacy_registration_observed(IOService *display) {
    native_legacy_registration_calls = native_legacy_registration_calls + 1;
    OSSerialize *xml = OSSerialize::withCapacity(2048);
    if (xml && display->serializeProperties(xml)) {
        unsigned size = xml->getLength();
        if (size >= sizeof(native_legacy_properties)) size = sizeof(native_legacy_properties) - 1;
        memcpy(native_legacy_properties, xml->text(), size);
        native_legacy_properties[size] = 0;
        native_legacy_properties_length = size;
    }
    OSSafeReleaseNULL(xml);
}

void native_legacy_client_enter(task_t task, uint32_t type) {
    native_legacy_client_calls = native_legacy_client_calls + 1;
    native_legacy_client_task = reinterpret_cast<uintptr_t>(task);
    native_legacy_client_type = type;
    native_legacy_client_pid = task ? proc_pid(static_cast<proc_t>(get_bsdtask_info(task))) : 0;
}

void native_legacy_client_observed(IOReturn status, IOUserClient *client) {
    native_legacy_client_status = status;
    native_legacy_client_object = reinterpret_cast<uintptr_t>(client);
    if (client) strlcpy(native_legacy_client_class, client->getMetaClass()->getClassName(), sizeof(native_legacy_client_class));
}

__attribute__((noinline)) bool native_legacy_gop_mapping_observed(IOService *object, IOMemoryMap *mapping,
                                                                  uint32_t width, uint32_t height) {
    if (reinterpret_cast<uintptr_t>(object) != native_legacy_object) {
        panic("NativeLegacyDisplay: wrong mapping owner");
    }
    native_legacy_gop_map = reinterpret_cast<uintptr_t>(mapping);
    native_legacy_gop_virtual = mapping->getVirtualAddress();
    native_legacy_gop_physical = mapping->getPhysicalAddress();
    native_legacy_gop_bytes = mapping->getLength();
    native_legacy_gop_width = width;
    native_legacy_gop_height = height;
    if (boot_progress_pulse_anchor && !diagnosticAnchorMapping) {
        PE_Video anchorVideo = {};
        if (!PE_current_console(&anchorVideo) && anchorVideo.v_depth == 32 &&
            anchorVideo.v_rowBytes <= 65536 &&
            anchorVideo.v_width == width && anchorVideo.v_height == height &&
            anchorVideo.v_baseAddr == mapping->getPhysicalAddress() && !anchorVideo.v_rotate) {
            mapping->retain();
            if (boot_progress_pulse_anchor(mapping->getVirtualAddress(), mapping->getLength(), width, height,
                                           static_cast<unsigned>(anchorVideo.v_rowBytes))) {
                diagnosticAnchorMapping = mapping;
            } else {
                mapping->release();
            }
        }
    }
    unsigned enabled = 0;
    PE_parse_boot_argn("offline-legacy-unit-scale", &enabled, sizeof(enabled));
    if (!enabled) return true;
    native_legacy_unit_scale_calls = native_legacy_unit_scale_calls + 1;
    native_legacy_unit_scale_status = 1;
    unsigned phase = 0;
    PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
    PE_Video video = {};
    if (enabled < 1u || enabled > 3u || phase != 4u || unitScaleChosen || PE_current_console(&video) ||
        video.v_width != width || video.v_height != height || video.v_rotate ||
        mapping->getPhysicalAddress() != video.v_baseAddr) {
        return false;
    }
    unitScaleChosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!unitScaleChosen ||
        !publishOrMatchWord(unitScaleChosen, "display-scale", enabled, unitScaleAdded) ||
        !publishOrMatchWord(unitScaleChosen, "display-rotation", video.v_rotate, unitRotationAdded)) {
        finishUnitScalePolicy(false);
        return false;
    }
    OSData *scale = OSDynamicCast(OSData, unitScaleChosen->getProperty("display-scale"));
    OSData *rotation = OSDynamicCast(OSData, unitScaleChosen->getProperty("display-rotation"));
    uint32_t actualScale = 0, actualRotation = 0;
    if (!scale || !rotation || scale->getLength() != 4 || rotation->getLength() != 4) {
        finishUnitScalePolicy(false);
        return false;
    }
    memcpy(&actualScale, scale->getBytesNoCopy(), 4);
    memcpy(&actualRotation, rotation->getBytesNoCopy(), 4);
    native_legacy_chosen_scale = actualScale;
    native_legacy_chosen_rotation = actualRotation;
    native_legacy_unit_scale_status = (actualScale == enabled && actualRotation == video.v_rotate) ? 0 : 2;
    if (native_legacy_unit_scale_status) {
        finishUnitScalePolicy(false);
        return false;
    }
    return true;
}

__attribute__((noreturn, noinline)) void native_legacy_backend_guard(unsigned slot, void *object, void *caller) {
    native_legacy_guard_slot = slot;
    native_legacy_guard_object = reinterpret_cast<uintptr_t>(object);
    native_legacy_guard_caller = reinterpret_cast<uintptr_t>(caller);
    panic("NativeLegacyDisplay: leaf=%u caller=%llx stage=%u PM=%u swap=%u/%u copy=%08x bytes=%llu retire=%u handoff=%u/%u",
          slot, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(caller)), native_legacy_stage, native_legacy_pm_stage,
          native_legacy_swap_validation_result, native_legacy_swap_validation_reason,
          static_cast<unsigned>(native_legacy_transfer_status), native_legacy_transfer_bytes,
          native_legacy_retirement_calls, native_legacy_prepare_reason, native_legacy_prepare_attempts);
}

void native_legacy_display_probe(void) {
    if (native_legacy_stage) return;
    native_legacy_stage = 1u;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) { native_legacy_display_checkpoint(); return; }
    native_legacy_display_static_init();
    native_gop_presenter_static_init();
    native_legacy_meta_status = OSMetaClass::postModLoad(handle);
    if (native_legacy_meta_status) { native_legacy_display_checkpoint(); return; }
    PE_Video video = {};
    native_legacy_stage = 2u;
    if (PE_current_console(&video) || !video.v_baseAddr || !video.v_width || !video.v_height ||
        video.v_depth != 32 || video.v_rotate || video.v_width > 16384 || video.v_height > 16384 ||
        video.v_rowBytes < video.v_width * 4 || video.v_rowBytes > UINT64_MAX / video.v_height) {
        native_legacy_display_checkpoint();
        return;
    }
    IOService *display = native_legacy_display_allocate();
    native_legacy_object = reinterpret_cast<uintptr_t>(display);
    if (!display) { native_legacy_display_checkpoint(); return; }
    native_legacy_object_size = display->getMetaClass()->getClassSize();
    native_legacy_parent_match = (display->metaCast("IOMobileFramebufferLegacy") &&
                                  display->metaCast("IOMobileFramebuffer") &&
                                  display->metaCast("IOService"));
    native_legacy_stage = 3u;
    native_legacy_init_result = display->init();
    unsigned phase = 1u;
    PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
    if (native_legacy_init_result && (phase == 2u || phase == 3u || phase == 4u)) {
        pendingLegacyDisplay = display;
        return;
    }
    native_legacy_stage = 7u;
    display->release();
    native_legacy_released = 1u;
    native_legacy_stage = 8u;
    native_legacy_display_checkpoint();
}

void native_legacy_display_late_probe(void) {
    native_keystore_probe();
    orin_platform_misc_start();
#if defined(XNU_ORIN_NVIDIA_GPU) && XNU_ORIN_NVIDIA_GPU
    nvidia_gpu_probe();
#endif
    orin_ethernet_probe();
    orin_hda_audio_probe();
    orin_usb_xhci_probe();
    orin_bluetooth_host_probe();
    orin_wifi_probe();
    orin_video_boot_start();

    IOService *display = pendingLegacyDisplay;
    if (!display) { native_legacy_display_checkpoint(); return; }
    pendingLegacyDisplay = nullptr;

    native_legacy_surface_status = OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
    OSDictionary *matching = OSDictionary::withCapacity(1);
    {
        const OSObject *names[] = {
            OSString::withCString("IOCoreSurfaceRoot"),
            OSString::withCString("IOSurfaceRoot"),
        };
        OSArray *list = (names[0] && names[1]) ? OSArray::withObjects(names, 2) : nullptr;
        if (!matching || !list || !matching->setObject(gIONameMatchKey, list)) OSSafeReleaseNULL(matching);
        OSSafeReleaseNULL(list);
        for (const OSObject *name : names) {
            if (name) name->release();
        }
    }
    IOService *surface = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
    native_legacy_surface_found = (surface != nullptr);
    OSSafeReleaseNULL(surface);
    OSSafeReleaseNULL(matching);

    PE_Video video = {};
    if (!native_legacy_surface_status && native_legacy_surface_found && !PE_current_console(&video) &&
        video.v_baseAddr && video.v_width && video.v_height && video.v_depth == 32 &&
        !video.v_rotate && video.v_width <= 16384 && video.v_height <= 16384 &&
        video.v_rowBytes >= video.v_width * 4 && video.v_rowBytes <= UINT64_MAX / video.v_height) {
        native_legacy_video_base = video.v_baseAddr;
        native_legacy_video_bytes = video.v_rowBytes * video.v_height;
        native_legacy_stage = 4u;
        IOService *nub = new IOService;
        native_legacy_nub = reinterpret_cast<uintptr_t>(nub);
        bool nubAttached = false, nubStarted = false, attached = false, started = false;
        IORegistryEntry *displayTreeParent = nullptr;
        bool dtAttached = false;
        IOService *parent = IOService::getResourceService();
        IODeviceMemory *memory = IODeviceMemory::withRange(video.v_baseAddr, video.v_rowBytes * video.v_height);
        OSArray *ranges = OSArray::withCapacity(1);
        if (nub && memory && ranges && parent && nub->init()) {
            ranges->setObject(memory);
            nub->setDeviceMemory(ranges);
            nub->setName("NativeGOPFramebuffer");
            // Report a non-zero physical density for 1920x1080 so WindowServer does not see 0x0 inches.
            const uint32_t dotsPerInch = 110u;
            if (OSData *pitch = OSData::withBytes(&dotsPerInch, sizeof(dotsPerInch))) {
                nub->setProperty("dot-pitch", pitch);
                pitch->release();
            }
            nubAttached = nub->attach(parent);
            if (nubAttached) nubStarted = nub->start(parent);
            if (nubStarted) {
                unsigned phase = 0;
                PE_parse_boot_argn("offline-legacy-phase", &phase, sizeof(phase));
                if (phase == 4u) {
                    displayTreeParent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
                    const char type[] = "display-subsystem";
                    OSData *data = OSData::withBytes(type, sizeof(type));
                    if (displayTreeParent && data && nub->setProperty("device_type", data)) {
                        nub->setName("gop-display", gIODTPlane);
                        dtAttached = nub->attachToParent(displayTreeParent, gIODTPlane);
                    }
                    OSSafeReleaseNULL(data);
                    native_legacy_dt_attached = dtAttached;
                }
                if (phase == 3u) {
                    IOService *presenter = native_gop_presenter_create();
                    bool presenterAttached = false;
                    if (presenter && presenter->init() && (presenterAttached = presenter->attach(nub)) && presenter->start(nub)) {
                        orin_active_gop_presenter = presenter;
                        orin_active_gop_nub = nub;
                        nub = nullptr;
                        nubAttached = false;
                        nubStarted = false;
                    } else {
                        if (presenterAttached) presenter->detach(nub);
                        OSSafeReleaseNULL(presenter);
                    }
                } else {
                    SInt32 score = 0;
                    native_legacy_probe_match = (phase != 4u || dtAttached) && display->probe(nub, &score) == display;
                    if (native_legacy_probe_match) attached = display->attach(nub);
                    if (attached) {
                        orin_display_probe(static_cast<uint32_t>(video.v_width),
                                           static_cast<uint32_t>(video.v_height),
                                           video.v_baseAddr,
                                           video.v_rowBytes * video.v_height,
                                           video.v_rowBytes);
                        native_legacy_stage = 5u;
                        started = display->start(nub);
                        native_legacy_start_result = started;
                    }
                    if (started && phase == 4u) {
                        orin_active_legacy_display = display;
                        orin_active_gop_nub = nub;
                        if (orin_disp_drv::gOrinDisp.phase4Diag[0] != '\0') {
                            display->setProperty("OrinDispPhase4Diag", orin_disp_drv::gOrinDisp.phase4Diag);
                        }
                        display->setProperty("OrinDispActiveMaxLayers",
                                             static_cast<unsigned long long>(orin_disp_active_max_layers), 32);
                        native_legacy_stage = 10u;
                        unsigned gpu = 0, half = 1, wc = 0, unitScale = 0, vsyncHz = 0;
                        PE_parse_boot_argn("fb-gpu", &gpu, sizeof(gpu));
                        PE_parse_boot_argn("fb-half", &half, sizeof(half));
                        PE_parse_boot_argn("legacy-gop-wc", &wc, sizeof(wc));
                        PE_parse_boot_argn("offline-legacy-unit-scale", &unitScale, sizeof(unitScale));
                        PE_parse_boot_argn("vsync", &vsyncHz, sizeof(vsyncHz));
                        if (gpu == 1u) {
                            IOService *handoff = native_gop_presenter_create();
                            IOService *home = IOService::getResourceService();
                            bool handoffAttached = false;
                            if (handoff && home) native_gop_presenter_set_source(handoff, nub);
                            if (handoff && home && handoff->init() &&
                                (handoffAttached = handoff->attach(home)) && handoff->start(home)) {
                                gpuHandoffPresenter = handoff;
                            } else {
                                if (handoffAttached) handoff->detach(home);
                                OSSafeReleaseNULL(handoff);
                                kprintf("OrinLegacyDisplay: NativeGOPPresenter handoff start failed\n");
                            }
                        }
                        finishUnitScalePolicy(true);
                        OSSafeReleaseNULL(displayTreeParent);
                        kprintf("OrinLegacyDisplay: NativeLegacyDisplay published on %ux%u rb=%llu pa=0x%llx fb-half=%u fb-gpu=%u handoff=%u wc=%u scale=%u vsync=%u layers=%u\n",
                                static_cast<unsigned>(video.v_width), static_cast<unsigned>(video.v_height),
                                static_cast<unsigned long long>(video.v_rowBytes),
                                static_cast<unsigned long long>(video.v_baseAddr),
                                half, gpu, gpuHandoffPresenter ? 1u : 0u, wc, unitScale, vsyncHz,
                                static_cast<unsigned>(orin_disp_active_max_layers));
                        native_legacy_display_checkpoint();
                        return;
                    }
                }
            }
        }
        native_legacy_stage = 6u;
        finishUnitScalePolicy(false);
        if (started) display->stop(nub);
        if (attached) display->detach(nub);
        if (dtAttached) nub->detachFromParent(displayTreeParent, gIODTPlane);
        if (nubStarted) nub->stop(parent);
        if (nubAttached) nub->detach(parent);
        OSSafeReleaseNULL(ranges);
        OSSafeReleaseNULL(memory);
        OSSafeReleaseNULL(nub);
        OSSafeReleaseNULL(displayTreeParent);
    }
    native_legacy_stage = 7u;
    display->release();
    native_legacy_released = 1u;
    native_legacy_stage = 8u;
    native_legacy_display_checkpoint();
}

void orin_wait_display_ready(uint32_t timeout_ms) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("offline-legacy-register", &enabled, sizeof(enabled)) || enabled != 1u) return;
    if (!timeout_ms) timeout_ms = 3000u;
    for (uint32_t elapsed = 0; elapsed < timeout_ms; elapsed += 10u) {
        const uint32_t st = __atomic_load_n(&native_legacy_stage, __ATOMIC_ACQUIRE);
        if (st >= 8u) return;
        IOSleep(10);
    }
}
}
