// SPDX-License-Identifier: BSD-2-Clause-Patent
// Phase 2 Realtek RTL8852BE (10ec:b852) Rtw89Wifi runtime driver for Jetson AGX Orin 64G.
//
// Gated by boot-arg wifi>=2 (wifi=1 default remains Phase 1 strictly read-only probe).
// Bridges Tegra234 PCIe C5 (0005:01:00.0, BAR2 0x2b28000000 1 MiB, SMMU smmu_niso0
// 0x12000000 SID 0x14, DesignWare iMSI GIC SPI 54) + 32 MiB contiguous DMA arena +
// VFS firmware (/private/var/ngpu/firmware/rtw89/rtw8852b_fw-1.bin) + kern_control
// socket (org.unixnu.wifi.control) into Rtw89Wifi (nw_abi.h) -> OrinWifiController (en1).
#include "OrinWifiRtw89.h"
#include "OrinWifiFirmware.h"
#include "TegraBpmp.h"
#include "nw_abi.h"
#include "nw_control_endpoint.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/kern_control.h>
#include <sys/kern_control_private.h>
#include <sys/kpi_mbuf.h>
#include <stdarg.h>
#include <string.h>

extern "C" int orin_wifi_firmware_read(const char *name, uint8_t **data, size_t *size);
extern "C" bool orin_wifi_controller_start(const uint8_t mac[6]);
extern "C" void orin_wifi_net_start(const uint8_t mac[6]);
extern "C" IOReturn armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *)
    __attribute__((weak_import));

#define RTW_LOG(fmt, ...)            \
  do {                               \
    kprintf(fmt, ##__VA_ARGS__);     \
    IOLog(fmt, ##__VA_ARGS__);       \
  } while (0)

extern "C" volatile int32_t orin_wifi_driver_stage = 0;
extern "C" volatile uint32_t orin_wifi_msi_count = 0;

namespace {

using namespace orin_wifi_rtw89;

volatile int gDriverStarted = 0;

// DesignWare PCIe iMSI receiver registers in DBI (0x3a080000) and Tegra234 APPL (0x141a0000),
// matching Linux drivers/pci/controller/dwc/pcie-tegra194.c.
constexpr uint32_t kApplIntrEnL0 = 0x08U;
constexpr uint32_t kApplIntrStatusL0 = 0x0cU;
constexpr uint32_t kApplMsiCtrl2 = 0xb0U;
constexpr uint32_t kApplIntrEnMsiRcv = 1U << 4;
constexpr uint32_t kApplIntrEnSysMsi = 1U << 31;
constexpr uint32_t kDbiMsiAddrLo = 0x820U;
constexpr uint32_t kDbiMsiAddrHi = 0x824U;
constexpr uint32_t kDbiMsiEnable0 = 0x828U;
constexpr uint32_t kDbiMsiMask0 = 0x82cU;
constexpr uint32_t kDbiMsiStatus0 = 0x830U;

// 32 MiB contiguous physically-backed DMA arena (16 KiB pages, Normal-NC map for coherent rings/skbs).
constexpr size_t kDmaArenaBytes = 32U * 1024U * 1024U;
constexpr size_t kDmaChunkBytes = 4096U;
constexpr size_t kDmaMaxBlocks = 8192U;

struct DmaBlock {
  uint32_t offset;
  uint32_t size;
  bool inUse;
};

struct DmaArena {
  IOBufferMemoryDescriptor *desc = nullptr;
  IOMemoryMap *ncMap = nullptr;
  uint8_t *va = nullptr;
  uint64_t pa = 0;
  size_t bytes = 0;
  IOLock *lock = nullptr;
  DmaBlock blocks[kDmaMaxBlocks] = {};
  uint32_t blockCount = 0;
  uint32_t allocFails = 0;
  uint32_t bumpOff = 4096U; // Page 0 reserved as MSI doorbell target sink
};

DmaArena gArena;
IOMemoryMap *gSmmuMap = nullptr;
IOMemoryMap *gApplMap = nullptr;
IOMemoryMap *gDbiMap = nullptr;
IOMemoryMap *gCfgMap = nullptr;
IOMemoryMap *gBar2Map = nullptr;
volatile uint32_t *gAppl = nullptr;
volatile uint32_t *gDbi = nullptr;
volatile uint32_t *gCfg = nullptr;
volatile uint8_t *gBar2 = nullptr;
uint32_t gPcieCap = 0x70U;
uint32_t gMsiCap = 0x50U;
volatile uint32_t gMsiPending = 0U;
volatile uint32_t gWakeFlag = 0U;
bool gMsiAttached = false;

IOMemoryMap *mapMmio(uint64_t phys, size_t size) {
  IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
  if (!mem) return nullptr;
  IOMemoryMap *map = mem->map(kIOMapInhibitCache);
  mem->release();
  if (!map || !map->getVirtualAddress() || map->getLength() < size) {
    OSSafeReleaseNULL(map);
    return nullptr;
  }
  return map;
}

inline void dcacheCleanInvalidate(void *ptr, size_t bytes) {
  if (!ptr || !bytes) return;
#if defined(__aarch64__)
  uintptr_t cur = reinterpret_cast<uintptr_t>(ptr) & ~63ULL;
  const uintptr_t end = reinterpret_cast<uintptr_t>(ptr) + bytes;
  for (; cur < end; cur += 64U) {
    __asm__ volatile("dc civac, %0" : : "r"(cur) : "memory");
  }
#endif
  dmaFullBarrier();
}

bool arenaInit() {
  if (gArena.va) return true;
  gArena.lock = IOLockAlloc();
  if (!gArena.lock) return false;
  const IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
  gArena.desc = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, opts, kDmaArenaBytes, 16384U);
  if (!gArena.desc) return false;
  IOByteCount segLen = 0;
  gArena.pa = gArena.desc->getPhysicalSegment(0, &segLen);
  uint8_t *wb = static_cast<uint8_t *>(gArena.desc->getBytesNoCopy());
  if (!gArena.pa || !wb || segLen < kDmaArenaBytes) return false;
  memset(wb, 0, kDmaArenaBytes);
  dcacheCleanInvalidate(wb, kDmaArenaBytes);
  gArena.ncMap = gArena.desc->map(kIOMapWriteCombineCache);
  if (!gArena.ncMap || !gArena.ncMap->getVirtualAddress() || gArena.ncMap->getLength() < kDmaArenaBytes) {
    return false;
  }
  gArena.va = reinterpret_cast<uint8_t *>(gArena.ncMap->getVirtualAddress());
  gArena.bytes = kDmaArenaBytes;
  RTW_LOG("OrinRtw89: DMA arena pa=0x%llx..0x%llx (%zu MiB NC)\n",
          static_cast<unsigned long long>(gArena.pa),
          static_cast<unsigned long long>(gArena.pa + gArena.bytes - 1ULL),
          gArena.bytes / (1024U * 1024U));
  return true;
}

void *arenaAlloc(size_t n, uint64_t *bus) {
  if (!gArena.va || n == 0) return nullptr;
  const uint32_t aligned = static_cast<uint32_t>((n + kDmaChunkBytes - 1U) & ~(kDmaChunkBytes - 1U));
  IOLockLock(gArena.lock);
  for (uint32_t i = 0; i < gArena.blockCount; ++i) {
    if (!gArena.blocks[i].inUse && gArena.blocks[i].size >= aligned &&
        gArena.blocks[i].size <= aligned * 2U) {
      gArena.blocks[i].inUse = true;
      const uint32_t off = gArena.blocks[i].offset;
      IOLockUnlock(gArena.lock);
      memset(gArena.va + off, 0, aligned);
      dmaFullBarrier();
      if (bus) *bus = gArena.pa + off;
      return gArena.va + off;
    }
  }
  if (gArena.bumpOff + aligned > gArena.bytes || gArena.blockCount >= kDmaMaxBlocks) {
    const uint32_t fails = ++gArena.allocFails;
    const uint32_t used = gArena.bumpOff;
    const uint32_t cnt = gArena.blockCount;
    IOLockUnlock(gArena.lock);
    if (fails <= 8U) {
      RTW_LOG("OrinRtw89: arenaAlloc(%zu) FAILED (used=%u/%zu blocks=%u/%zu)\n",
              n, used, gArena.bytes, cnt, kDmaMaxBlocks);
    }
    return nullptr;
  }
  const uint32_t off = gArena.bumpOff;
  gArena.bumpOff += aligned;
  gArena.blocks[gArena.blockCount++] = {off, aligned, true};
  IOLockUnlock(gArena.lock);
  memset(gArena.va + off, 0, aligned);
  dmaFullBarrier();
  if (bus) *bus = gArena.pa + off;
  return gArena.va + off;
}

void arenaFree(void *p) {
  if (!p || !gArena.va) return;
  const uintptr_t diff = reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(gArena.va);
  if (diff >= gArena.bytes) return;
  IOLockLock(gArena.lock);
  for (uint32_t i = 0; i < gArena.blockCount; ++i) {
    if (gArena.blocks[i].offset == diff) {
      gArena.blocks[i].inUse = false;
      break;
    }
  }
  IOLockUnlock(gArena.lock);
}

// --- lx_platform callbacks ---
uint64_t pNowNs() {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns;
}
uint64_t pBoottimeNs() {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
  return ns;
}
uint64_t pNowMs() { return pNowNs() / 1000000ULL; }
void pSleepMs(unsigned int ms) { IOSleep(ms ? ms : 1U); }
void pDelayUs(unsigned int us) { IODelay(us); }
void pHalt() { for (;;) IOSleep(1000); }

void pLog(int level, const char *line) {
  if (!line || level > 6) return;
  RTW_LOG("OrinRtw89[%d]: %s\n", level, line);
}

void *pAlloc(size_t n) {
  uint8_t *p = static_cast<uint8_t *>(IOMallocData(n + 16U));
  if (!p) return nullptr;
  *reinterpret_cast<size_t *>(p) = n + 16U;
  return p + 16U;
}

void pFree(void *q) {
  if (!q) return;
  uint8_t *p = static_cast<uint8_t *>(q) - 16U;
  IOFreeData(p, *reinterpret_cast<size_t *>(p));
}

void *pDmaAlloc(size_t n, uint64_t *bus) { return arenaAlloc(n, bus); }
void pDmaFree(size_t, void *p, uint64_t) { arenaFree(p); }

uint64_t pDmaMap(void *p, size_t, int) {
  if (!gArena.va || !p) return 0;
  const uintptr_t addr = reinterpret_cast<uintptr_t>(p);
  const uintptr_t base = reinterpret_cast<uintptr_t>(gArena.va);
  if (addr < base || addr >= base + gArena.bytes) return 0;
  return gArena.pa + (addr - base);
}

void pDmaSync(uint64_t, size_t, int) { dmaFullBarrier(); }

// Firmware cache (boot-lifetime, loaded once from /private/var/ngpu/firmware/rtw89/).
struct FwSlot {
  char name[48];
  uint8_t *data;
  size_t size;
  bool loaded;
};
FwSlot gFwSlots[4] = {};

int pFwGet(const char *path, const uint8_t **data, size_t *size) {
  if (!path || !data || !size) return -22;
  const char *base = path;
  for (const char *c = path; *c; ++c) {
    if (*c == '/') base = c + 1;
  }
  for (auto &s : gFwSlots) {
    if (s.loaded && strcmp(s.name, base) == 0) {
      *data = s.data;
      *size = s.size;
      return 0;
    }
  }
  uint8_t *buf = nullptr;
  size_t len = 0;
  const int err = orin_wifi_firmware_read(base, &buf, &len);
  if (err != 0 || !buf || len == 0) return -2;
  for (auto &s : gFwSlots) {
    if (!s.loaded) {
      strlcpy(s.name, base, sizeof(s.name));
      s.data = buf;
      s.size = len;
      s.loaded = true;
      break;
    }
  }
  RTW_LOG("OrinRtw89: loaded firmware %s (%zu B)\n", base, len);
  *data = buf;
  *size = len;
  return 0;
}

void pPoll() {
  uint32_t vecs = __atomic_exchange_n(&gMsiPending, 0U, __ATOMIC_ACQ_REL);
  if (!vecs && gDbi) {
    const uint32_t st = gDbi[kDbiMsiStatus0 / 4U];
    if (st && st != 0xffffffffU) {
      gDbi[kDbiMsiStatus0 / 4U] = st;
      vecs = st;
    }
  }
  if (!vecs && gBar2) {
    const uint32_t himr = *reinterpret_cast<volatile uint32_t *>(gBar2 + kRegPcieHimr00);
    const uint32_t hisr = *reinterpret_cast<volatile uint32_t *>(gBar2 + kRegPcieHisr00);
    if (hisr != 0xffffffffU && (hisr & himr) != 0U) {
      vecs = 1U;
    }
  }
  if (vecs) {
    nw_wifi_irq_pending(vecs);
  }
}

// --- PCIe C5 config + MSI callbacks ---
int pCfgRead(int off, int size, uint32_t *v) {
  if (!gCfg || !v) return -5;
  uint32_t o = static_cast<uint32_t>(off);
  if (o & 0x80000000U) o = gPcieCap + (o & 0x7fffffffU);
  if (o >= 0x1000U || (size != 1 && size != 2 && size != 4) || o + static_cast<uint32_t>(size) > 0x1000U) {
    return -22;
  }
  auto *cfg8 = reinterpret_cast<volatile uint8_t *>(gCfg);
  if (size == 1) {
    *v = cfg8[o];
  } else if (size == 2 && (o & 1U) == 0U) {
    *v = *reinterpret_cast<volatile uint16_t *>(cfg8 + o);
  } else if (size == 4 && (o & 3U) == 0U) {
    *v = *reinterpret_cast<volatile uint32_t *>(cfg8 + o);
  } else {
    const uint32_t w = gCfg[(o & ~3U) / 4U];
    *v = (size == 2) ? ((w >> ((o & 2U) * 8U)) & 0xffffU) : ((w >> ((o & 3U) * 8U)) & 0xffU);
  }
  return 0;
}

int pCfgWrite(int off, int size, uint32_t v) {
  if (!gCfg) return -5;
  uint32_t o = static_cast<uint32_t>(off);
  if (o & 0x80000000U) o = gPcieCap + (o & 0x7fffffffU);
  if (o >= 0x1000U || (size != 1 && size != 2 && size != 4) || o + static_cast<uint32_t>(size) > 0x1000U) {
    return -22;
  }
  auto *cfg8 = reinterpret_cast<volatile uint8_t *>(gCfg);
  if (size == 1) {
    cfg8[o] = static_cast<uint8_t>(v & 0xffU);
  } else if (size == 2 && (o & 1U) == 0U) {
    *reinterpret_cast<volatile uint16_t *>(cfg8 + o) = static_cast<uint16_t>(v & 0xffffU);
  } else if (size == 4 && (o & 3U) == 0U) {
    *reinterpret_cast<volatile uint32_t *>(cfg8 + o) = v;
  } else {
    const unsigned shift = ((size == 2) ? (o & 2U) : (o & 3U)) * 8U;
    const uint32_t mask = ((size == 2) ? 0xffffU : 0xffU) << shift;
    gCfg[(o & ~3U) / 4U] = (gCfg[(o & ~3U) / 4U] & ~mask) | ((v << shift) & mask);
  }
  dmaFullBarrier();
  return 0;
}

int pMsiTarget(uint32_t *lo, uint32_t *hi, uint32_t *data) {
  if (!gArena.pa || !lo || !hi || !data) return -12;
  *lo = static_cast<uint32_t>(gArena.pa & 0xffffffffULL);
  *hi = static_cast<uint32_t>(gArena.pa >> 32);
  *data = 0U;
  return 0;
}

void msiIrqHandler(void *) {
  if (!gDbi) return;
  const uint32_t st = gDbi[kDbiMsiStatus0 / 4U];
  if (st) gDbi[kDbiMsiStatus0 / 4U] = st;
  if (gAppl) {
    const uint32_t l0 = gAppl[kApplIntrStatusL0 / 4U];
    if (l0 & kApplIntrEnMsiRcv) gAppl[kApplIntrStatusL0 / 4U] = kApplIntrEnMsiRcv;
  }
  __atomic_fetch_add(&orin_wifi_msi_count, 1U, __ATOMIC_RELAXED);
  __atomic_fetch_or(&gMsiPending, st ? st : 1U, __ATOMIC_RELEASE);
  __atomic_store_n(&gWakeFlag, 1U, __ATOMIC_RELEASE);
  thread_wakeup(event_t(&gWakeFlag));
}

void attachMsi() {
  if (!armcpu_spi_attach || !gDbi || !gArena.pa) return;
  if (gAppl) {
    gAppl[kApplIntrStatusL0 / 4U] = 0xffffffffU;
    gAppl[kApplMsiCtrl2 / 4U] = 0xffffffffU;
  }
  gDbi[kDbiMsiStatus0 / 4U] = 0xffffffffU;
  gDbi[kDbiMsiAddrLo / 4U] = static_cast<uint32_t>(gArena.pa & 0xffffffffULL);
  gDbi[kDbiMsiAddrHi / 4U] = static_cast<uint32_t>(gArena.pa >> 32);
  gDbi[kDbiMsiMask0 / 4U] = 0U;
  gDbi[kDbiMsiEnable0 / 4U] = 0xffffffffU;
  if (gAppl) {
    const uint32_t en = gAppl[kApplIntrEnL0 / 4U] | kApplIntrEnSysMsi | kApplIntrEnMsiRcv;
    gAppl[kApplIntrEnL0 / 4U] = en;
  }
  dmaFullBarrier();
  uint32_t rb = 0U;
  uint64_t router = 0ULL;
  const IOReturn rc = armcpu_spi_attach(32U + kPcieC5MsiSpi, false, msiIrqHandler, nullptr, &rb, &router);
  gMsiAttached = (rc == kIOReturnSuccess);
  const uint32_t applEn = gAppl ? gAppl[kApplIntrEnL0 / 4U] : 0U;
  RTW_LOG("OrinRtw89: DesignWare iMSI GIC SPI %u attach rc=0x%x rb=0x%x appl_en=0x%08x target=0x%llx\n",
          32U + kPcieC5MsiSpi, static_cast<unsigned>(rc), rb, applEn,
          static_cast<unsigned long long>(gArena.pa));
}

void waitWake(unsigned ms) {
  if (__atomic_exchange_n(&gWakeFlag, 0U, __ATOMIC_ACQ_REL)) return;
  assert_wait_timeout(event_t(&gWakeFlag), THREAD_UNINT, ms, NSEC_PER_MSEC);
  if (__atomic_exchange_n(&gWakeFlag, 0U, __ATOMIC_ACQ_REL)) {
    clear_wait(current_thread(), THREAD_AWAKENED);
    return;
  }
  thread_block(THREAD_CONTINUE_NULL);
  __atomic_store_n(&gWakeFlag, 0U, __ATOMIC_RELEASE);
}

// --- org.unixnu.wifi.control kern_control endpoint for unixnu-wpa_supplicant ---
struct ControlClient {
  uint64_t session;
  uint32_t unit;
};
kern_ctl_ref gControlRef = nullptr;
IOLock *gControlLock = nullptr;
ControlClient *gControlClient = nullptr;

errno_t mapControlErr(int status) {
  switch (status) {
    case NW_CONTROL_OK: return 0;
    case NW_CONTROL_INVALID: return EINVAL;
    case NW_CONTROL_BUSY: return EWOULDBLOCK;
    case NW_CONTROL_NOT_READY: return ENXIO;
    case NW_CONTROL_AUTH_FAILED: return EACCES;
    case NW_CONTROL_TIMED_OUT: return ETIMEDOUT;
    case NW_CONTROL_UNSUPPORTED: return EOPNOTSUPP;
    case NW_CONTROL_NO_MEMORY: return ENOBUFS;
    case NW_CONTROL_NOT_FOUND: return ENOENT;
    case NW_CONTROL_STALE: return ESTALE;
    default: return EIO;
  }
}

errno_t ctlConnect(kern_ctl_ref, sockaddr_ctl *addr, void **info) {
  auto *c = static_cast<ControlClient *>(IOMallocData(sizeof(ControlClient)));
  if (!c) return ENOMEM;
  const int st = nw_wifi_control_attach(&c->session);
  if (st) {
    IOFreeData(c, sizeof(*c));
    return mapControlErr(st);
  }
  c->unit = addr->sc_unit;
  IOLockLock(gControlLock);
  gControlClient = c;
  IOLockUnlock(gControlLock);
  *info = c;
  return 0;
}

errno_t ctlDisconnect(kern_ctl_ref, uint32_t, void *info) {
  if (!info) return 0;
  auto *c = static_cast<ControlClient *>(info);
  nw_wifi_control_detach(c->session);
  IOLockLock(gControlLock);
  if (gControlClient == c) gControlClient = nullptr;
  IOLockUnlock(gControlLock);
  IOFreeData(c, sizeof(*c));
  return 0;
}

int ctlReadMbuf(void *src, void *dst, size_t len) {
  return mbuf_copydata(static_cast<mbuf_t>(src), 0, len, dst);
}

errno_t ctlSend(kern_ctl_ref, uint32_t, void *info, mbuf_t pkt, int) {
  auto *c = static_cast<ControlClient *>(info);
  const int st = nw_wifi_control_receive(c->session, mbuf_pkthdr_len(pkt), ctlReadMbuf, pkt);
  mbuf_freem(pkt);
  return mapControlErr(st);
}

void ctlRcvd(kern_ctl_ref, uint32_t, void *info, int) {
  nw_wifi_control_writable(static_cast<ControlClient *>(info)->session);
}

errno_t ctlGetOpt(kern_ctl_ref, uint32_t, void *info, int opt, void *bytes, size_t *len) {
  if (opt != NW_CONTROL_GET_SESSION) return ENOPROTOOPT;
  if (!len) return EINVAL;
  if (!bytes || *len < sizeof(uint64_t)) {
    *len = sizeof(uint64_t);
    return EMSGSIZE;
  }
  const uint64_t sid = static_cast<ControlClient *>(info)->session;
  memcpy(bytes, &sid, sizeof(sid));
  *len = sizeof(sid);
  return 0;
}

int ctlTxToUser(void *, uint64_t session, const void *bytes, size_t len) {
  IOLockLock(gControlLock);
  const bool active = (gControlClient && gControlClient->session == session);
  const uint32_t unit = active ? gControlClient->unit : 0U;
  IOLockUnlock(gControlLock);
  if (!active) return NW_CONTROL_SEND_CLOSED;
  const errno_t rc = ctl_enqueuedata(gControlRef, unit, const_cast<void *>(bytes), len, CTL_DATA_EOR);
  if (!rc) return NW_CONTROL_SEND_OK;
  return (rc == ENOBUFS || rc == EWOULDBLOCK) ? NW_CONTROL_SEND_AGAIN : NW_CONTROL_SEND_CLOSED;
}

void ctlWake(void *) {
  __atomic_store_n(&gWakeFlag, 1U, __ATOMIC_RELEASE);
  thread_wakeup(event_t(&gWakeFlag));
}

int controlStart() {
  if (gControlRef) return 0;
  gControlLock = IOLockAlloc();
  if (!gControlLock) return ENOMEM;
  kern_ctl_reg reg{};
  snprintf(reg.ctl_name, sizeof(reg.ctl_name), "%s", NW_CONTROL_NAME);
  reg.ctl_flags = CTL_FLAG_PRIVILEGED | CTL_FLAG_REG_EXTENDED;
  reg.ctl_sendsize = 256 * 1024;
  reg.ctl_recvsize = 512 * 1024;
  reg.ctl_connect = ctlConnect;
  reg.ctl_disconnect = ctlDisconnect;
  reg.ctl_send = ctlSend;
  reg.ctl_getopt = ctlGetOpt;
  reg.ctl_rcvd = ctlRcvd;
  const errno_t rc = ctl_register(&reg, &gControlRef);
  if (rc) return rc;
  const nw_control_transport tr{nullptr, ctlTxToUser, ctlWake};
  return mapControlErr(nw_wifi_control_transport_set(&tr));
}

struct MmioCtx {
  volatile uint8_t *base;
  size_t bytes;
};

int smmuRead32(void *cookie, size_t off, uint32_t *out) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  if (!ctx || !ctx->base || !out || off > ctx->bytes - 4U || (off & 3U)) return -1;
  *out = *reinterpret_cast<volatile uint32_t *>(ctx->base + off);
  return 0;
}

int smmuWrite32(void *cookie, size_t off, uint32_t val) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  if (!ctx || !ctx->base || off > ctx->bytes - 4U || (off & 3U)) return -1;
  *reinterpret_cast<volatile uint32_t *>(ctx->base + off) = val;
  dmaFullBarrier();
  return 0;
}

int smmuBarrier(void *) {
  dmaFullBarrier();
  return 0;
}

void driverWorker(void *, wait_result_t) {
  orin_wifi_driver_stage = 1;
  // 1. Ensure SMMU-500 smmu_niso0 (0x12000000) SID 0x14 is bypassed for DMA.
  gSmmuMap = mapMmio(kSmmuNiso0Base, kSmmuMapBytes);
  if (!gSmmuMap) {
    orin_wifi_driver_stage = -1;
    thread_terminate(current_thread());
    return;
  }
  MmioCtx sctx = {reinterpret_cast<volatile uint8_t *>(gSmmuMap->getVirtualAddress()), gSmmuMap->getLength()};
  SmmuIo sio = {&sctx, sctx.bytes, smmuRead32, smmuWrite32, smmuBarrier};
  SmmuStreamReport srep = {};
  if (configureSmmuStreamBypass(sio, kPcieC5StreamId, &srep) != Status::Ok) {
    RTW_LOG("OrinRtw89: SMMU SID 0x14 bypass failed action=%u\n", static_cast<unsigned>(srep.action));
    orin_wifi_driver_stage = -2;
    thread_terminate(current_thread());
    return;
  }

  // 2. Map PCIe C5 APPL, DBI, ECAM Bus 1 (fallback CFG0), and BAR2 (1 MiB).
  gApplMap = mapMmio(kPcieC5ApplBase, kPcieC5ApplSize);
  gDbiMap = mapMmio(kPcieC5DbiBase, kPcieC5DbiSize);
  gCfgMap = mapMmio(kPcieC5EcamBus1Base, kPcieC5EcamBus1Size);
  if (!gCfgMap) gCfgMap = mapMmio(kPcieC5CfgBase, kPcieC5CfgSize);
  gBar2Map = mapMmio(kRtl8852beBar2Default, kRtl8852beBar2Size);
  if (!gApplMap || !gDbiMap || !gCfgMap || !gBar2Map) {
    orin_wifi_driver_stage = -3;
    RTW_LOG("OrinRtw89: PCIe C5 MMIO map failed\n");
    thread_terminate(current_thread());
    return;
  }
  gAppl = reinterpret_cast<volatile uint32_t *>(gApplMap->getVirtualAddress());
  gDbi = reinterpret_cast<volatile uint32_t *>(gDbiMap->getVirtualAddress());
  gCfg = reinterpret_cast<volatile uint32_t *>(gCfgMap->getVirtualAddress());
  gBar2 = reinterpret_cast<volatile uint8_t *>(gBar2Map->getVirtualAddress());

  // Walk capability list for PCIe (0x10) and MSI (0x05) offsets.
  uint8_t cap = static_cast<uint8_t>(gCfg[0x34 / 4U] & 0xffU);
  for (unsigned i = 0; cap >= 0x40U && i < 48U; ++i) {
    const uint32_t w = gCfg[cap / 4U];
    if ((w & 0xffU) == 0x10U) gPcieCap = cap;
    if ((w & 0xffU) == 0x05U) gMsiCap = cap;
    cap = static_cast<uint8_t>((w >> 8) & 0xffU);
  }
  // Enable BusMaster + MemSpace + INTx Disable (for MSI) on endpoint.
  const uint32_t cmdSts = gCfg[0x04 / 4U];
  gCfg[0x04 / 4U] = (cmdSts & 0xffffU) | kPciCmdMemSpace | kPciCmdBusMaster | kPciCmdIntxDisable;
  dmaFullBarrier();

  // 3. Allocate 32 MiB contiguous DMA arena and wait for Data addon firmware.
  if (!arenaInit()) {
    orin_wifi_driver_stage = -4;
    RTW_LOG("OrinRtw89: 32 MiB DMA arena allocation failed\n");
    thread_terminate(current_thread());
    return;
  }
  orin_wifi_driver_stage = 2;

  const uint8_t *fwProbe = nullptr;
  size_t fwProbeLen = 0;
  for (unsigned wait = 0; wait < 120U; ++wait) {
    if (pFwGet(ORIN_WIFI_FW_PRIMARY, &fwProbe, &fwProbeLen) == 0) break;
    IOSleep(500);
  }
  if (!fwProbe) {
    orin_wifi_driver_stage = -5;
    RTW_LOG("OrinRtw89: %s not available under %s\n", ORIN_WIFI_FW_PRIMARY, ORIN_WIFI_FIRMWARE_ROOT);
    thread_terminate(current_thread());
    return;
  }
  orin_wifi_driver_stage = 3;

  // 4. Register org.unixnu.wifi.control + DesignWare iMSI SPI 54 + start Rtw89Wifi.
  static const lx_platform plat = {
      pNowMs, pSleepMs, pPoll, pLog, pHalt, pAlloc, pFree,
      pDmaAlloc, pDmaFree, pDmaMap, pDmaSync, pFwGet,
      pNowNs, pBoottimeNs, pDelayUs, nullptr, nullptr,
  };
  nw_wifi_set_platform(&plat);
  const int ctlRc = controlStart();
  if (ctlRc != 0) {
    RTW_LOG("OrinRtw89: kern_control register failed rc=%d\n", ctlRc);
  }
  attachMsi();
  nw_wifi_irq_mode(gMsiAttached ? 1 : 0);

  const uint32_t vidDid = gCfg[0];
  static nw_board board = {};
  board.bar = const_cast<uint8_t *>(gBar2);
  board.bar_len = kRtl8852beBar2Size;
  board.device_id = static_cast<uint16_t>(vidDid >> 16);
  board.vendor_id = static_cast<uint16_t>(vidDid & 0xffffU);
  board.bar_index = 2U;
  board.msi_cap = static_cast<uint16_t>(gMsiCap);
  board.irq_base = 32 + static_cast<int>(kPcieC5MsiSpi);
  board.cfg_read = pCfgRead;
  board.cfg_write = pCfgWrite;
  board.msi_target = pMsiTarget;
  board.pci_mrrs = 256U;

  uint32_t l1Pre = 0U, l1Post = 0U;
  pCfgRead(0x719, 1, &l1Pre);
  const int rc = nw_wifi_start(&plat, &board);
  pCfgRead(0x719, 1, &l1Post);
  if (rc != 0) {
    const uint32_t desaL = *reinterpret_cast<volatile uint32_t *>(gBar2 + 0x1160U);
    const uint32_t desaH = *reinterpret_cast<volatile uint32_t *>(gBar2 + 0x1164U);
    const uint32_t idx12 = *reinterpret_cast<volatile uint32_t *>(gBar2 + 0x1080U);
    orin_wifi_driver_stage = -6;
    RTW_LOG("OrinRtw89: nw_wifi_start failed rc=%d cfg719=0x%02x->0x%02x ch12_desa=0x%x:%08x idx=0x%08x blocks=%u fails=%u\n",
            rc, l1Pre, l1Post, desaH, desaL, idx12, gArena.blockCount, gArena.allocFails);
    thread_terminate(current_thread());
    return;
  }
  orin_wifi_driver_stage = 4;
  uint32_t msiCtl = 0U;
  pCfgRead(static_cast<int>(gMsiCap), 4, &msiCtl);
  const uint32_t himr00 = *reinterpret_cast<volatile uint32_t *>(gBar2 + kRegPcieHimr00);
  const uint32_t hisr00 = *reinterpret_cast<volatile uint32_t *>(gBar2 + kRegPcieHisr00);
  RTW_LOG("OrinRtw89: nw_wifi_start OK (vid:did=0x%08x msi=%u msi_ctl=0x%08x himr=0x%08x hisr=0x%08x cfg719=0x%02x->0x%02x blocks=%u)\n",
          vidDid, gMsiAttached ? 1U : 0U, msiCtl, himr00, hisr00, l1Pre, l1Post, gArena.blockCount);

  // 5. Pump nw_wifi_step(); once MAC is ready, publish en1 OrinWifiController + OrinWifiNet.
  bool netStarted = false;
  for (;;) {
    const int busy = nw_wifi_step();
    if (!netStarted) {
      nw_wifi_status st{};
      nw_wifi_status_get(&st);
      if (st.state >= NW_STA_IDLE && isValidMac(st.mac)) {
        netStarted = true;
        orin_wifi_driver_stage = 5;
        RTW_LOG("OrinRtw89: radio ready MAC %02x:%02x:%02x:%02x:%02x:%02x -> starting en1\n",
                st.mac[0], st.mac[1], st.mac[2], st.mac[3], st.mac[4], st.mac[5]);
        if (orin_wifi_controller_start(st.mac)) {
          orin_wifi_net_start(st.mac);
          orin_wifi_driver_stage = 6;
        }
      }
    }
    if (!busy) {
      const unsigned waitMs = nw_wifi_wait_ms(gMsiAttached ? 25U : 2U);
      if (waitMs > 0U) waitWake(waitMs);
    }
  }
}

} // namespace

extern "C" void orin_wifi_logf(int level, const char *fmt, ...) {
  char line[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  pLog(level, line);
}

extern "C" void orin_wifi_wake(void) {
  __atomic_store_n(&gWakeFlag, 1U, __ATOMIC_RELEASE);
  thread_wakeup(event_t(&gWakeFlag));
}

extern "C" int orin_wifi_file(const char *name, const uint8_t **data, size_t *size) {
  return pFwGet(name, data, size);
}

extern "C" void orin_wifi_rtw89_driver_start(void) {
  if (__atomic_exchange_n(&gDriverStarted, 1, __ATOMIC_ACQ_REL) != 0) return;
  thread_t th = nullptr;
  if (kernel_thread_start(driverWorker, nullptr, &th) == KERN_SUCCESS) {
    thread_deallocate(th);
  } else {
    orin_wifi_driver_stage = -99;
    RTW_LOG("OrinRtw89: failed to start driver worker\n");
  }
}
