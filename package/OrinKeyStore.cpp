// SPDX-License-Identifier: BSD-2-Clause-Patent
// AppleKeyStoreState integration for Jetson AGX Orin 64G (macos-27.3-26C5035r),
// aligned with UniXNU-sheng/package/KeyStoreProbe.cpp.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSKext.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
extern "C" int uart_getc(void);
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST) && __has_include("NativeKeyStoreIdentityFile.h")
#include "NativeKeyStoreIdentityFile.h"
#define ORIN_HAVE_AKS_IDENTITY_FILE 1
#endif
#if defined(KERNEL) && !defined(NATIVE_AKS_HOST_TEST) && __has_include("NativeKeyStoreKeybagFile.h")
#include <kern/clock.h>
#include <libkern/OSAtomic.h>
#include "NativeKeyStoreKeybagFile.h"
#define ORIN_HAVE_AKS_KEYBAG_FILE 1
#endif

extern kmod_info_t g_kernel_kmod_info;
extern "C" int proc_selfpid(void) __attribute__((weak_import));
extern "C" void proc_selfname(char *buf, int size);
extern "C" unsigned kauth_getuid(void);
#if defined(ORIN_HAVE_AKS_IDENTITY_FILE) || defined(ORIN_HAVE_AKS_KEYBAG_FILE)
extern "C" volatile dev_t native_owner_data_device __attribute__((weak_import));
extern "C" volatile int native_owner_data_stage __attribute__((weak_import));
extern "C" volatile int native_owner_data_status __attribute__((weak_import));
#endif
extern "C" int32_t native_aks_keybag_load_slots(const uint8_t *slot0, const uint8_t *slot1) __attribute__((weak_import));
extern "C" void orin_fp_publish_platform_properties(void) __attribute__((weak_import));
extern "C" void native_keyevents_static_init(void) __asm__("__GLOBAL__sub_I_NativeKeyStoreEvents.cpp");
extern "C" IOService *native_keyevents_allocate(void);

extern "C" {
volatile uint32_t native_keyevents_stage, native_keyevents_refused_opens;
volatile int native_keyevents_status = -1;
volatile uint64_t native_keyevents_service;
volatile uint32_t native_aks_opens, native_aks_calls, native_aks_user_calls;
volatile uint32_t native_aks_last_selector;
volatile int32_t native_aks_last_result;
volatile uint32_t native_aks_last_in_count;
volatile uint64_t native_aks_last_in0;
volatile uint32_t native_keystore_stage;
volatile int native_keystore_load_status = -1;
volatile uint64_t native_keystore_service;
volatile uint32_t native_keystore_class_size;

bool native_aks_state_enabled(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 0;
        cached = PE_parse_boot_argn("aks", &value, sizeof(value)) && value == 1u;
    }
    return cached == 1;
}

void native_keyevents_open_refused(void) {
    const uint32_t count = __atomic_add_fetch(&native_keyevents_refused_opens, 1u, __ATOMIC_RELAXED);
    if (count == 1u) {
        kprintf("OrinKeyStore: AppleKeyStore open refused (aks=%u)\n",
                native_aks_state_enabled() ? 1u : 0u);
    }
}

uint32_t native_aks_lock_state(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned value = 0;
        if (!PE_parse_boot_argn("aks-sls", &value, sizeof(value)) || value > 7u) value = 0u;
        cached = static_cast<int>(value);
    }
    return static_cast<uint32_t>(cached);
}

int native_aks_per_user_not_found(void) {
    static int cached = -2;
    if (cached == -2) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        int mode = 1;
#else
        int mode = 0;
#endif
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-user-notfound", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

int native_aks_per_user_enabled(void) {
    static int cached = -2;
    if (cached == -2) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        int mode = 1;
#else
        int mode = 0;
#endif
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-per-user", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

int native_aks_soft_screen_lock(void) {
    static int cached = -2;
    if (cached == -2) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        int mode = 1;
#else
        int mode = 0;
#endif
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-screen-lock", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

int native_aks_ref_key_enabled(void) {
    static int cached = -2;
    if (cached == -2) {
#if defined(XNU_TARGET_OS_OSX) && XNU_TARGET_OS_OSX
        int mode = 0;
#else
        int mode = 1;
#endif
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-refkey", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

int native_aks_keybag_enabled(void) {
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0;
        if (PE_parse_boot_argn("aks-keybag", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

int native_aks_passcode_reset(void) {
    static int cached = -2;
    if (cached == -2) {
        int mode = 0;
        unsigned value = 0;
        if (PE_parse_boot_argn("passcode-reset", &value, sizeof(value))) {
            mode = (value != 0u) ? 1 : 0;
        }
        cached = mode;
    }
    return cached;
}

#ifdef ORIN_HAVE_AKS_KEYBAG_FILE
static IOLock *volatile gKeybagLock = nullptr;

static IOLock *keybag_lock_get(void) {
    IOLock *lk = __atomic_load_n(&gKeybagLock, __ATOMIC_ACQUIRE);
    if (!lk) {
        IOLock *created = IOLockAlloc();
        if (!created) return nullptr;
        IOLock *expected = nullptr;
        if (__atomic_compare_exchange_n(&gKeybagLock, &expected, created, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            lk = created;
        } else {
            IOLockFree(created);
            lk = expected;
        }
    }
    return lk;
}

static bool keybag_data_ready(void) {
    return &native_owner_data_device && &native_owner_data_stage && &native_owner_data_status &&
           native_owner_data_stage >= 4 && native_owner_data_status == 0 && native_owner_data_device != NODEV;
}

void native_aks_keybag_lock(void) {
    if (IOLock *lk = keybag_lock_get()) IOLockLock(lk);
}

void native_aks_keybag_unlock(void) {
    if (IOLock *lk = __atomic_load_n(&gKeybagLock, __ATOMIC_ACQUIRE)) IOLockUnlock(lk);
}

extern "C" int orin_xnu_copyin(uint64_t uaddr, void *kaddr, size_t len) __asm__("_copyin") __attribute__((weak_import));

int native_aks_keybag_copyin(uint64_t uaddr, void *dst, size_t len) {
    if (!dst || len == 0) return 0;
    if (!&orin_xnu_copyin) return 14;  // EFAULT
    return orin_xnu_copyin(uaddr, dst, len);
}

uint64_t native_aks_keybag_now_seconds(void) {
    clock_sec_t sec = 0;
    clock_nsec_t nsec = 0;
    clock_get_system_nanotime(&sec, &nsec);
    return static_cast<uint64_t>(sec);
}

void *native_aks_keybag_alloc_scratch(size_t bytes) {
    if (!bytes || bytes > (32u * 1024u * 1024u)) return nullptr;
    return IOMallocData(bytes);
}

void native_aks_keybag_free_scratch(void *ptr, size_t bytes) {
    if (!ptr) return;
    if (bytes) {
        volatile uint8_t *p = static_cast<volatile uint8_t *>(ptr);
        for (size_t i = 0; i < bytes; ++i) p[i] = 0;
    }
    IOFreeData(ptr, bytes);
}

bool native_aks_keybag_write_slot(uint32_t slotIndex, const uint8_t slotData[4096]) {
    if (!keybag_data_ready() || !slotData || slotIndex > 1u) return false;
    return unixnu::aks_keybag_file::writeSlot(native_owner_data_device, slotIndex, slotData) == 0;
}

static void native_aks_keybag_try_load(void) {
    static volatile uint32_t gKeybagLoaded = 0;
    if (__atomic_load_n(&gKeybagLoaded, __ATOMIC_ACQUIRE) != 0) return;
    if (native_aks_keybag_enabled() <= 0 || !&native_aks_keybag_load_slots || !keybag_data_ready()) return;
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gKeybagLoaded, &expected, 1u, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    constexpr size_t kDual = unixnu::aks_keybag::kDualSlotBytes;
    uint8_t *buf = static_cast<uint8_t *>(IOMallocData(kDual));
    if (!buf) {
        __atomic_store_n(&gKeybagLoaded, 0u, __ATOMIC_RELEASE);
        return;
    }
    memset(buf, 0, kDual);
    int err = unixnu::aks_keybag_file::loadDualSlots(native_owner_data_device, buf);
    if (err == 0 || err == ENOENT) {
        (void)native_aks_keybag_load_slots(buf, buf + unixnu::aks_keybag::kSlotSize);
    } else {
        __atomic_store_n(&gKeybagLoaded, 2u, __ATOMIC_RELEASE);
    }
    native_aks_keybag_free_scratch(buf, kDual);
}
#endif

size_t native_aks_device_id(uint8_t *out, size_t capacity) {
    if (!out || capacity == 0u) return 0u;
#ifdef ORIN_HAVE_AKS_IDENTITY_FILE
    static uint8_t cachedFileId[unixnu::aks_identity::kIdentityBytes];
    static bool cachedFileValid = false;
    unsigned fileMode = 0;
    if (capacity >= unixnu::aks_identity::kIdentityBytes &&
        PE_parse_boot_argn("aks-data-identity", &fileMode, sizeof(fileMode)) && fileMode >= 1u) {
        if (!cachedFileValid && &native_owner_data_device && &native_owner_data_stage && &native_owner_data_status &&
            native_owner_data_stage >= 4 && native_owner_data_status == 0 && native_owner_data_device != NODEV) {
            uint8_t loaded[unixnu::aks_identity::kIdentityBytes] = {};
            if (unixnu::aks_identity::loadOrCreateDataIdentity(native_owner_data_device, loaded, fileMode >= 2u) == 0) {
                memcpy(cachedFileId, loaded, sizeof(cachedFileId));
                cachedFileValid = true;
            }
        }
        if (cachedFileValid) {
            memcpy(out, cachedFileId, sizeof(cachedFileId));
            return sizeof(cachedFileId);
        }
    }
#endif
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    OSData *id = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
    size_t n = 0u;
    if (id && id->getLength() >= 8u && id->getLength() <= capacity) {
        const uint8_t *bytes = static_cast<const uint8_t *>(id->getBytesNoCopy());
        bool nonzero = false;
        for (unsigned i = 0; i < id->getLength(); ++i) {
            out[i] = bytes[i];
            nonzero |= (bytes[i] != 0u);
        }
        if (nonzero) n = id->getLength();
    }
    OSSafeReleaseNULL(chosen);
    return n;
}

void native_aks_opened(void) {
    const uint32_t count = __atomic_add_fetch(&native_aks_opens, 1u, __ATOMIC_RELAXED);
#ifdef ORIN_HAVE_AKS_KEYBAG_FILE
    native_aks_keybag_try_load();
#endif
    if (count == 1u) {
        kprintf("OrinKeyStore: AppleKeyStore user client opened (keybag=%d)\n",
                native_aks_keybag_enabled());
    }
}

void native_aks_call(uint32_t selector, int32_t result) {
    __atomic_add_fetch(&native_aks_calls, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&native_aks_last_selector, selector, __ATOMIC_RELAXED);
    __atomic_store_n(&native_aks_last_result, result, __ATOMIC_RELAXED);
}

void native_aks_call_detail(uint32_t selector, uint32_t scalar_in_count, uint64_t scalar_in0, int32_t result) {
    if (scalar_in_count >= 1u) {
        int32_t bag = 0;
        const uint32_t low = static_cast<uint32_t>(scalar_in0);
        memcpy(&bag, &low, sizeof(bag));
        if (bag < -3 && bag != -6) {
            __atomic_add_fetch(&native_aks_user_calls, 1u, __ATOMIC_RELAXED);
        }
    }
    __atomic_store_n(&native_aks_last_selector, selector, __ATOMIC_RELAXED);
    __atomic_store_n(&native_aks_last_in_count, scalar_in_count, __ATOMIC_RELAXED);
    __atomic_store_n(&native_aks_last_in0, scalar_in0, __ATOMIC_RELAXED);
    __atomic_store_n(&native_aks_last_result, result, __ATOMIC_RELAXED);
}

uint32_t native_aks_caller_uid(void) { return kauth_getuid(); }

int native_aks_caller_is_lastatus(void) {
    char name[32] = {};
    proc_selfname(name, sizeof(name));
    static const char wanted[] = "lastatus";
    for (size_t i = 0; i < sizeof(wanted); ++i) {
        if (name[i] != wanted[i]) return 0;
    }
    return 1;
}

static void native_keyevents_probe(void) {
    unsigned enabled = 0, original = 0;
    if (!PE_parse_boot_argn("offline-key-events", &enabled, sizeof(enabled)) || enabled != 1u ||
        native_keyevents_stage) {
        return;
    }
    native_keyevents_stage = 1u;
    PE_parse_boot_argn("offline-keystore", &original, sizeof(original));
    native_keyevents_status = kIOReturnNotPermitted;
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) {
        native_keyevents_status = kIOReturnNoDevice;
        return;
    }
    OSData *data = OSDynamicCast(OSData, chosen->getProperty("ephemeral-storage"));
    uint32_t ephemeral = 0;
    if (data && data->getLength() == sizeof(ephemeral)) {
        memcpy(&ephemeral, data->getBytesNoCopy(), sizeof(ephemeral));
    }
    OSSafeReleaseNULL(chosen);
    if ((ephemeral != 1u && !native_aks_state_enabled()) || original) return;

    const OSSymbol *name = OSSymbol::withCString("AppleKeyStore");
    const bool absent = name && !OSMetaClass::getMetaClassWithName(name);
    OSSafeReleaseNULL(name);
    if (!absent) return;

    IOService *provider = IOService::getResourceService();
    if (!provider) return;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return;
    native_keyevents_static_init();
    native_keyevents_status = OSMetaClass::postModLoad(handle);
    if (native_keyevents_status) return;
    native_keyevents_stage = 2u;

    IOService *service = native_keyevents_allocate();
    const bool initialized = service && service->init();
    if (initialized) {
        service->setProperty(
            "NativeSandboxGrantProcess",
            "contextstored,ContextStoreAgent,audiomxd,pboard,usernotificationsd,linkd,"
            "siriinferenced,siriknowledged,sharingd,coreservicesd,lsd,WindowServer,"
            "loginwindow,talagentd,Finder,Dock,com.apple.dock.extra,SystemUIServer,"
            "ControlCenter,MenuBarAgent,SystemSettings,iconservicesagent,iconservicesd,"
            "WallpaperAgent,WallpaperAerialsExtension,WallpaperImageExtension,"
            "transparencyd,StatusKitAgent,mlhostd");
    }
    const bool attached = initialized && service->attach(provider);
    const bool started = attached && service->start(provider);
    if (!started) {
        if (attached) service->detach(provider);
        OSSafeReleaseNULL(service);
        native_keyevents_status = kIOReturnError;
        return;
    }
    native_keyevents_service = reinterpret_cast<uintptr_t>(service);
    native_keyevents_status = kIOReturnSuccess;
    native_keyevents_stage = 3u;
    kprintf("OrinKeyStore: AppleKeyStore started (aks=%u sls=%u refkey=%d)\n",
            native_aks_state_enabled() ? 1u : 0u, native_aks_lock_state(), native_aks_ref_key_enabled());
}

static volatile uint32_t gOrinUartResetStarted = 0;

static void orin_uart_reset_thread(void *, wait_result_t) {
    static const char kMagic[] = "!!ORIN_RESET!!";
    constexpr size_t kMagicLen = sizeof(kMagic) - 1u;
    // Drain any stale boot RX bytes before arming matcher.
    IOSleep(1500);
    while (uart_getc() >= 0) {}
    size_t matched = 0;
    for (;;) {
        int ch = uart_getc();
        if (ch < 0) {
            IOSleep(100);
            continue;
        }
        const char c = static_cast<char>(ch);
        if (c == kMagic[matched]) {
            if (++matched == kMagicLen) {
                printf("\nOrinReset: host UART !!ORIN_RESET!! received -> PSCI SYSTEM_RESET\n");
                PEHaltRestart(kPERestartCPU);
                matched = 0;
            }
        } else {
            matched = (c == kMagic[0]) ? 1u : 0u;
        }
    }
}

static void orin_start_uart_reset_poller(void) {
    uint32_t tcu = 0;
    if (!PE_parse_boot_argn("tegra-tcu", &tcu, sizeof(tcu)) || tcu == 0u) return;
    uint32_t expected = 0;
    if (!__atomic_compare_exchange_n(&gOrinUartResetStarted, &expected, 1u, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return;
    }
    thread_t th = THREAD_NULL;
    if (kernel_thread_start(orin_uart_reset_thread, nullptr, &th) == KERN_SUCCESS && th != THREAD_NULL) {
        thread_deallocate(th);
    }
}

void native_keystore_probe(void) {
    orin_start_uart_reset_poller();
    if (&orin_fp_publish_platform_properties) {
        orin_fp_publish_platform_properties();
    }
    native_keyevents_probe();
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("offline-keystore", &enabled, sizeof(enabled)) || enabled != 1u ||
        native_keystore_stage) {
        return;
    }
    native_keystore_stage = 1u;
    native_keystore_load_status = OSKext::loadKextWithIdentifier(
        "com.apple.driver.AppleSEPKeyStore", true, false,
        kOSKextExcludeNone, kOSKextExcludeNone, nullptr);
    native_keystore_stage = 2u;
    if (!native_keystore_load_status) {
        OSDictionary *matching = IOService::serviceMatching("AppleKeyStore");
        IOService *service = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
        native_keystore_service = reinterpret_cast<uintptr_t>(service);
        if (service) native_keystore_class_size = service->getMetaClass()->getClassSize();
        OSSafeReleaseNULL(service);
        OSSafeReleaseNULL(matching);
    }
    native_keystore_stage = 3u;
}
}
