// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bare-metal RTL8125B (rev 04, 10ec:8125) IOEthernetController (en0) for
// Jetson AGX Orin 64G (macos-27.3-26C5035r), validated against
// net-ether-26C5035r.json.
//
// Gated by boot-args ethernet=1 and rtl8125=1 (default 1 when ethernet=1;
// rtl8125=0 forces the virtual stub link). If SMMU, PCIe C1, or BAR2 probe
// fails, falls back cleanly to the virtual stub so clocksyncd never stalls.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSMetaClass.h>
#include <pexpert/pexpert.h>
#include <sys/kpi_mbuf.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#define __PRIVATE_SPI__
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#include <IOKit/network/IOOutputQueue.h>
#pragma clang diagnostic pop

#include "OrinRtl8125.h"
#include "TegraBpmp.h"

#define RTL_LOG(fmt, ...)                  \
  do {                                     \
    kprintf(fmt, ##__VA_ARGS__);           \
    IOLog(fmt, ##__VA_ARGS__);             \
  } while (0)

static_assert(sizeof(IOEthernetController) == ORIN_ETHERNET_CONTROLLER_SIZE,
              "IOEthernetController size matches 26C5035r collection");
static_assert(sizeof(IOEthernetInterface) == ORIN_ETHERNET_INTERFACE_SIZE,
              "IOEthernetInterface size matches 26C5035r collection");

extern kmod_info_t g_kernel_kmod_info;
extern "C" void orin_ethernet_static_init(void) __asm__("__GLOBAL__sub_I_OrinEthernet.cpp");
extern "C" volatile int orin_ethernet_state = 0;
extern "C" volatile uint32_t orin_ethernet_enabled = 0;
extern "C" volatile uint64_t orin_ethernet_tx_dropped = 0;
extern "C" volatile uint32_t orin_rtl8125_active = 0;
extern "C" volatile uint32_t orin_rtl8125_link_up = 0;
extern "C" volatile uint32_t orin_rtl8125_speed_mbps = 0;
extern "C" volatile uint64_t orin_rtl8125_rx_packets = 0;
extern "C" volatile uint64_t orin_rtl8125_tx_packets = 0;
extern "C" volatile uint64_t orin_rtl8125_rx_errors = 0;
extern "C" volatile uint64_t orin_rtl8125_tx_errors = 0;
extern "C" volatile uint32_t orin_rtl8125_smmu_action = 0xffU;

namespace {

using namespace orin_rtl8125;

constexpr UInt64 kStubLinkSpeedBps = 1000ULL * 1000ULL * 1000ULL;
constexpr uint32_t kPollActiveMs = 1U;
constexpr uint32_t kPollIdleMs = 5U;
constexpr uint32_t kLinkCheckIntervalMs = 250U;
constexpr uint32_t kPollStopTimeoutMs = 100U;

void deriveFallbackMac(uint8_t mac[6]) {
  mac[0] = 0x02u;
  mac[1] = 0x54u;
  mac[2] = 0x32u;
  mac[3] = 0x00u;
  mac[4] = 0x00u;
  mac[5] = 0x01u;
  IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
  OSData *chipId = chosen ? OSDynamicCast(OSData, chosen->getProperty("unique-chip-id")) : nullptr;
  if (chipId && chipId->getLength() >= 8u && chipId->getBytesNoCopy()) {
    const uint8_t *raw = static_cast<const uint8_t *>(chipId->getBytesNoCopy());
    mac[3] = static_cast<uint8_t>(raw[0] ^ raw[3] ^ raw[6]);
    mac[4] = static_cast<uint8_t>(raw[1] ^ raw[4] ^ raw[7]);
    mac[5] = static_cast<uint8_t>(raw[2] ^ raw[5]);
    if ((mac[3] | mac[4] | mac[5]) == 0u) mac[5] = 0x01u;
  }
  OSSafeReleaseNULL(chosen);
}

inline size_t dcacheLineSize() {
#if defined(__aarch64__)
  uint64_t ctr = 0;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
  return 4ULL << static_cast<unsigned>((ctr >> 16) & 0xfU);
#else
  return 64U;
#endif
}

inline void dcacheCleanRange(const void *ptr, size_t bytes) {
  if (!ptr || !bytes) return;
#if defined(__aarch64__)
  const size_t line = dcacheLineSize();
  uintptr_t cur = reinterpret_cast<uintptr_t>(ptr) & ~(line - 1U);
  const uintptr_t end = reinterpret_cast<uintptr_t>(ptr) + bytes;
  for (; cur < end; cur += line) {
    __asm__ volatile("dc cvac, %0" : : "r"(cur) : "memory");
  }
#else
  (void)ptr;
  (void)bytes;
#endif
  dmaFullBarrier();
}

inline void dcacheCleanInvalidateRange(void *ptr, size_t bytes) {
  if (!ptr || !bytes) return;
#if defined(__aarch64__)
  const size_t line = dcacheLineSize();
  uintptr_t cur = reinterpret_cast<uintptr_t>(ptr) & ~(line - 1U);
  const uintptr_t end = reinterpret_cast<uintptr_t>(ptr) + bytes;
  for (; cur < end; cur += line) {
    __asm__ volatile("dc civac, %0" : : "r"(cur) : "memory");
  }
#else
  (void)ptr;
  (void)bytes;
#endif
  dmaFullBarrier();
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

uint8_t nicRead8(void *cookie, uint32_t off) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  return *reinterpret_cast<volatile uint8_t *>(ctx->base + off);
}

uint16_t nicRead16(void *cookie, uint32_t off) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  return *reinterpret_cast<volatile uint16_t *>(ctx->base + off);
}

uint32_t nicRead32(void *cookie, uint32_t off) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  return *reinterpret_cast<volatile uint32_t *>(ctx->base + off);
}

void nicWrite8(void *cookie, uint32_t off, uint8_t val) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  *reinterpret_cast<volatile uint8_t *>(ctx->base + off) = val;
}

void nicWrite16(void *cookie, uint32_t off, uint16_t val) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  *reinterpret_cast<volatile uint16_t *>(ctx->base + off) = val;
}

void nicWrite32(void *cookie, uint32_t off, uint32_t val) {
  auto *ctx = static_cast<MmioCtx *>(cookie);
  *reinterpret_cast<volatile uint32_t *>(ctx->base + off) = val;
}

void nicBarrier(void *) {
  dmaFullBarrier();
}

void nicDelayUs(void *, uint32_t us) {
  IODelay(us);
}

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

} // namespace

class OrinEthernet : public IOEthernetController {
  OSDeclareDefaultStructors(OrinEthernet)
  IOEthernetInterface *interface = nullptr;
  const IONetworkMedium *medium = nullptr;
  uint8_t address[6] = {};

  IOMemoryMap *smmuMap = nullptr;
  IOMemoryMap *bar2Map = nullptr;
  MmioCtx bar2Ctx = {};
  RegIo regIo = {};

  IOBufferMemoryDescriptor *txRingDesc = nullptr;
  IOBufferMemoryDescriptor *rxRingDesc = nullptr;
  IOMemoryMap *txRingMap = nullptr;
  IOMemoryMap *rxRingMap = nullptr;
  Desc *txDescs = nullptr;
  Desc *rxDescs = nullptr;
  uint64_t txRingPhys = 0;
  uint64_t rxRingPhys = 0;

  IOBufferMemoryDescriptor *txBufDesc = nullptr;
  IOBufferMemoryDescriptor *rxBufDesc = nullptr;
  uint8_t *txBufVirt = nullptr;
  uint8_t *rxBufVirt = nullptr;
  uint64_t txBufPhys = 0;
  uint64_t rxBufPhys = 0;

  IOLock *hwLock = nullptr;
  RingState ring = {};
  bool hwActive = false;
  bool promiscMode = false;
  bool multicastMode = true;
  bool lastLinkUp = false;
  uint64_t lastLinkSpeedBps = 0;

  volatile uint32_t pollStarted = 0;
  volatile uint32_t pollStopReq = 0;
  volatile uint32_t pollExited = 0;

  bool allocContig(size_t bytes, bool uncachedMap, IOBufferMemoryDescriptor **outDesc,
                   IOMemoryMap **outMap, uint8_t **outVirt, uint64_t *outPhys);
  bool ensureSmmuBypass();
  bool probePcieC1(uint64_t *outBar2, uint8_t *outRev);
  bool initRtl8125();
  void releaseRtl8125();
  void applyRxFilterLocked();
  void updateLinkStatus(bool force);
  void startPollThread();
  void stopPollThread();
  void pollLoop();
  static void pollEntry(void *arg, wait_result_t);

public:
  bool start(IOService *provider) override;
  void stop(IOService *provider) override;
  UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }
  IOReturn getHardwareAddress(IOEthernetAddress *out) override {
    if (!out) return kIOReturnBadArgument;
    memcpy(out->bytes, address, sizeof(address));
    return kIOReturnSuccess;
  }
  IOReturn enable(IONetworkInterface *) override;
  IOReturn disable(IONetworkInterface *) override;
  UInt32 outputPacket(mbuf_t packet, void *) override;
  IOReturn setPromiscuousMode(bool active) override;
  IOReturn setMulticastMode(bool active) override;
  IOReturn setMulticastList(IOEthernetAddress *, UInt32 count) override;
};

OSDefineMetaClassAndStructors(OrinEthernet, IOEthernetController)

extern "C" IOService *volatile orin_ethernet_controller = nullptr;

bool OrinEthernet::allocContig(size_t bytes, bool uncachedMap, IOBufferMemoryDescriptor **outDesc,
                               IOMemoryMap **outMap, uint8_t **outVirt, uint64_t *outPhys) {
  if (!outDesc || !outVirt || !outPhys) return false;
  if (outMap) *outMap = nullptr;
  const size_t allocBytes = (bytes + kCpuPageSize16K - 1U) & ~size_t(kCpuPageSize16K - 1U);
  const IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
  IOBufferMemoryDescriptor *desc =
      IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, opts, allocBytes, kCpuPageSize16K);
  if (!desc) return false;
  IOByteCount segLen = 0;
  const uint64_t phys = desc->getPhysicalSegment(0, &segLen);
  uint8_t *wbVirt = static_cast<uint8_t *>(desc->getBytesNoCopy());
  if (!phys || !wbVirt || segLen < allocBytes || (phys & (kRingAlignBytes - 1ULL)) != 0ULL) {
    desc->release();
    return false;
  }
  bzero(wbVirt, allocBytes);
  dcacheCleanInvalidateRange(wbVirt, allocBytes);

  uint8_t *virt = wbVirt;
  if (uncachedMap) {
    if (!outMap) {
      desc->release();
      return false;
    }
    IOMemoryMap *ncMap = desc->map(kIOMapInhibitCache);
    if (!ncMap || !ncMap->getVirtualAddress() || ncMap->getLength() < allocBytes) {
      OSSafeReleaseNULL(ncMap);
      desc->release();
      return false;
    }
    *outMap = ncMap;
    virt = reinterpret_cast<uint8_t *>(ncMap->getVirtualAddress());
  }
  *outDesc = desc;
  *outVirt = virt;
  *outPhys = phys;
  return true;
}

bool OrinEthernet::ensureSmmuBypass() {
  smmuMap = mapMmio(kSmmuNiso1Base, kSmmuMapBytes);
  if (!smmuMap) {
    RTL_LOG("OrinRtl8125: failed to map SMMU 0x%llx\n", kSmmuNiso1Base);
    return false;
  }
  MmioCtx ctx = {reinterpret_cast<volatile uint8_t *>(smmuMap->getVirtualAddress()), smmuMap->getLength()};
  SmmuIo io = {&ctx, ctx.bytes, smmuRead32, smmuWrite32, smmuBarrier};
  SmmuStreamReport rep = inspectSmmuStream(io, kPcieC1StreamId);
  orin_rtl8125_smmu_action = static_cast<uint32_t>(rep.action);

  if (rep.action == SmmuStreamAction::GlobalBypass ||
      rep.action == SmmuStreamAction::MatchedBypass ||
      rep.action == SmmuStreamAction::UnmatchedBypass) {
    RTL_LOG("OrinRtl8125: SMMU sid=0x%x bypass ok action=%u IDR0=0x%x sCR0=0x%x\n",
            kPcieC1StreamId, static_cast<unsigned>(rep.action), rep.idr0, rep.scr0);
    return true;
  }

  const Status st = configureSmmuStreamBypass(io, kPcieC1StreamId, &rep);
  orin_rtl8125_smmu_action = static_cast<uint32_t>(rep.action);
  if (st != Status::Ok) {
    RTL_LOG("OrinRtl8125: SMMU sid=0x%x bypass failed st=%u action=%u GFSR=0x%x\n",
            kPcieC1StreamId, static_cast<unsigned>(st), static_cast<unsigned>(rep.action), rep.gfsr);
    return false;
  }
  RTL_LOG("OrinRtl8125: SMMU sid=0x%x set bypass slot=%u SMR=0x%x S2CR=0x%x\n",
          kPcieC1StreamId, rep.matchedSlot, rep.smr, rep.s2cr);
  return true;
}

constexpr uint32_t kPcieC1PowerDomainId = 9U;   // TEGRA234_POWER_DOMAIN_PCIEX1A
constexpr uint32_t kPcieC1CoreClockId = 221U;   // TEGRA234_CLK_PEX0_C1_CORE

bool checkPcieC1PowerAndClock() {
  IOMemoryMap *hspMap = mapMmio(TEGRA234_HSP_TOP0_PHYS, TEGRA234_HSP_TOP0_SIZE);
  IOMemoryMap *txMap = mapMmio(TEGRA234_BPMP_SHMEM_TX_PHYS, TEGRA234_BPMP_SHMEM_TX_SIZE);
  IOMemoryMap *rxMap = mapMmio(TEGRA234_BPMP_SHMEM_RX_PHYS, TEGRA234_BPMP_SHMEM_RX_SIZE);
  uint32_t pdState = 0xffU;
  int64_t rate = -1;
  bool ok = false;

  if (hspMap && txMap && rxMap) {
    tegra_bpmp_t bpmp = {};
    auto *hsp = reinterpret_cast<volatile uint8_t *>(hspMap->getVirtualAddress());
    auto *tx = reinterpret_cast<volatile uint8_t *>(txMap->getVirtualAddress());
    auto *rx = reinterpret_cast<volatile uint8_t *>(rxMap->getVirtualAddress());
    if (tegra_bpmp_init(&bpmp, hsp, TEGRA234_HSP_TOP0_SIZE, tx, rx, nicDelayUs, nullptr) == 0) {
      // Reuse channel 3 if NvidiaXnuProbe already established it; only sync on failure.
      if (*reinterpret_cast<volatile uint32_t *>(bpmp.tx_queue + 4U) == TEGRA_IVC_STATE_ESTABLISHED) {
        bpmp.synced = 1U;
      }
      uint32_t reply = 0U;
      if (tegra_bpmp_ping(&bpmp, 0x00504349U, &reply) == 0 ||
          (tegra_bpmp_channel_sync(&bpmp, 500000U) == 0 &&
           tegra_bpmp_ping(&bpmp, 0x00504349U, &reply) == 0)) {
        const int rcPd = tegra_bpmp_pg_get_state(&bpmp, kPcieC1PowerDomainId, &pdState);
        const int rcClk = tegra_bpmp_clk_get_rate(&bpmp, kPcieC1CoreClockId, &rate);
        ok = (rcPd == 0 && rcClk == 0 && pdState == BPMP_PG_STATE_ON && rate > 0);
      }
    }
  }
  OSSafeReleaseNULL(rxMap);
  OSSafeReleaseNULL(txMap);
  OSSafeReleaseNULL(hspMap);

  if (!ok) {
    RTL_LOG("OrinRtl8125: PCIe C1 power/clk OFF (pd=%u rate=%lld), skipping MMIO and using stub\n",
            pdState, static_cast<long long>(rate));
  }
  return ok;
}

bool probeConfigWindow(uint64_t base, size_t size, uint32_t *outVidDid,
                       uint8_t *outRev, uint16_t *outCmd, uint64_t *outBar2) {
  if (outVidDid) *outVidDid = 0xffffffffU;
  IOMemoryMap *cfgMap = mapMmio(base, size);
  if (!cfgMap) return false;
  volatile uint8_t *cfg = reinterpret_cast<volatile uint8_t *>(cfgMap->getVirtualAddress());
  const uint32_t vidDid = *reinterpret_cast<volatile uint32_t *>(cfg + kPciRegVendorDevice);
  if (outVidDid) *outVidDid = vidDid;
  if (vidDid != kPciVidDidRtl8125) {
    cfgMap->release();
    return false;
  }
  const uint8_t rev = static_cast<uint8_t>(*reinterpret_cast<volatile uint32_t *>(cfg + kPciRegRevClass) & 0xffU);
  const uint16_t cmd = *reinterpret_cast<volatile uint16_t *>(cfg + kPciRegCommand);
  const uint16_t want = static_cast<uint16_t>(cmd | kPciCmdMemSpace | kPciCmdBusMaster | kPciCmdIntxDisable);
  if (want != cmd) {
    *reinterpret_cast<volatile uint16_t *>(cfg + kPciRegCommand) = want;
    dmaFullBarrier();
  }
  const uint16_t cmdRb = *reinterpret_cast<volatile uint16_t *>(cfg + kPciRegCommand);
  const uint64_t bar2Lo = *reinterpret_cast<volatile uint32_t *>(cfg + kPciRegBar2Low);
  const uint64_t bar2Hi = *reinterpret_cast<volatile uint32_t *>(cfg + kPciRegBar2High);
  cfgMap->release();

  if ((cmdRb & (kPciCmdMemSpace | kPciCmdBusMaster)) != (kPciCmdMemSpace | kPciCmdBusMaster)) {
    RTL_LOG("OrinRtl8125: CFG 0x%llx failed to enable BusMaster+Mem CMD=0x%04x\n", base, cmdRb);
    return false;
  }
  if (outRev) *outRev = rev;
  if (outCmd) *outCmd = cmdRb;
  const uint64_t cfgBar2 = ((bar2Hi << 32) | bar2Lo) & ~0xfULL;
  if (outBar2 && isValidBar2Base(cfgBar2)) *outBar2 = cfgBar2;
  return true;
}

bool OrinEthernet::probePcieC1(uint64_t *outBar2, uint8_t *outRev) {
  if (!outBar2 || !outRev) return false;
  *outBar2 = kRtl8125Bar2Default;
  *outRev = 0U;

  // Guard against EL3 RAS abort when EDK2 tore down PCIe C1 on ExitBootServices.
  if (!checkPcieC1PowerAndClock()) {
    return false;
  }

  // Verify PCIe C1 APPL reports PERST# deasserted and LTSSM enabled before DBI/CFG access.
  IOMemoryMap *applMap = mapMmio(kPcieC1ApplBase, kPcieC1ApplSize);
  if (!applMap) {
    RTL_LOG("OrinRtl8125: failed to map PCIe C1 APPL 0x%llx\n", kPcieC1ApplBase);
    return false;
  }
  volatile uint8_t *appl = reinterpret_cast<volatile uint8_t *>(applMap->getVirtualAddress());
  const uint32_t pinmux = *reinterpret_cast<volatile uint32_t *>(appl + kPcieApplPinmux);
  const uint32_t ctrl = *reinterpret_cast<volatile uint32_t *>(appl + kPcieApplCtrl);
  const uint32_t dbg = *reinterpret_cast<volatile uint32_t *>(appl + kPcieApplDebug);
  applMap->release();
  RTL_LOG("OrinRtl8125: APPL PINMUX=0x%x CTRL=0x%x DEBUG=0x%x\n", pinmux, ctrl, dbg);
  if (!pcieC1ApplReady(pinmux, ctrl)) {
    RTL_LOG("OrinRtl8125: PCIe C1 not ready PINMUX=0x%x CTRL=0x%x\n", pinmux, ctrl);
    return false;
  }

  // Ensure Root Port memory decoding and bus mastering are enabled.
  IOMemoryMap *dbiMap = mapMmio(kPcieC1DbiBase, kPcieC1DbiSize);
  if (!dbiMap) {
    RTL_LOG("OrinRtl8125: failed to map PCIe C1 DBI 0x%llx\n", kPcieC1DbiBase);
    return false;
  }
  volatile uint8_t *dbi = reinterpret_cast<volatile uint8_t *>(dbiMap->getVirtualAddress());
  const uint32_t rpVidDid = *reinterpret_cast<volatile uint32_t *>(dbi + kPciRegVendorDevice);
  if (rpVidDid == 0xffffffffU || rpVidDid == 0U) {
    dbiMap->release();
    RTL_LOG("OrinRtl8125: PCIe C1 DBI invalid VID:DID=0x%08x\n", rpVidDid);
    return false;
  }
  const uint16_t rpCmd = *reinterpret_cast<volatile uint16_t *>(dbi + kPciRegCommand);
  const uint16_t rpWant = static_cast<uint16_t>(rpCmd | kPciCmdMemSpace | kPciCmdBusMaster);
  if (rpWant != rpCmd) {
    *reinterpret_cast<volatile uint16_t *>(dbi + kPciRegCommand) = rpWant;
    dmaFullBarrier();
  }
  const uint16_t rpCmdRb = *reinterpret_cast<volatile uint16_t *>(dbi + kPciRegCommand);
  dbiMap->release();
  RTL_LOG("OrinRtl8125: DBI VID:DID=0x%08x CMD=0x%04x->0x%04x\n", rpVidDid, rpCmd, rpCmdRb);

  // Try ECAM bus 1 first, then iATU CFG0, else fall back directly to BAR2.
  uint32_t ecamVidDid = 0xffffffffU;
  uint32_t cfgVidDid = 0xffffffffU;
  uint16_t epCmd = 0U;
  if (probeConfigWindow(kPcieC1EcamBus1Base, kPcieC1EcamBus1Size, &ecamVidDid, outRev, &epCmd, outBar2)) {
    RTL_LOG("OrinRtl8125: CFG via ECAM 0x%llx rev=0x%02x CMD=0x%04x BAR2=0x%llx\n",
            kPcieC1EcamBus1Base, *outRev, epCmd, *outBar2);
    return true;
  }
  if (probeConfigWindow(kPcieC1CfgBase, kPcieC1CfgSize, &cfgVidDid, outRev, &epCmd, outBar2)) {
    RTL_LOG("OrinRtl8125: CFG via CFG0 0x%llx rev=0x%02x CMD=0x%04x BAR2=0x%llx\n",
            kPcieC1CfgBase, *outRev, epCmd, *outBar2);
    return true;
  }
  RTL_LOG("OrinRtl8125: CFG/ECAM unavailable (ecam=0x%08x cfg=0x%08x), probing BAR2=0x%llx directly\n",
          ecamVidDid, cfgVidDid, *outBar2);
  return true;
}

bool OrinEthernet::initRtl8125() {
  uint32_t enableArg = 1U;
  if (PE_parse_boot_argn("rtl8125", &enableArg, sizeof(enableArg)) && enableArg == 0U) {
    RTL_LOG("OrinRtl8125: disabled by rtl8125=0, using stub\n");
    return false;
  }

  if (!ensureSmmuBypass()) {
    releaseRtl8125();
    return false;
  }

  uint64_t bar2Base = kRtl8125Bar2Default;
  uint8_t rev = 0U;
  if (!probePcieC1(&bar2Base, &rev)) {
    releaseRtl8125();
    return false;
  }

  bar2Map = mapMmio(bar2Base, kRtl8125Bar2Size);
  if (!bar2Map) {
    RTL_LOG("OrinRtl8125: failed to map BAR2 0x%llx\n", bar2Base);
    releaseRtl8125();
    return false;
  }
  bar2Ctx = {reinterpret_cast<volatile uint8_t *>(bar2Map->getVirtualAddress()), bar2Map->getLength()};
  regIo = {&bar2Ctx, nicRead8, nicRead16, nicRead32, nicWrite8, nicWrite16, nicWrite32, nicBarrier, nicDelayUs};

  const uint32_t txCfg = nicRead32(&bar2Ctx, kRegTxConfig);
  if (!isRtl8125Xid(txCfg)) {
    RTL_LOG("OrinRtl8125: unsupported TxConfig=0x%08x\n", txCfg);
    releaseRtl8125();
    return false;
  }

  // Descriptor rings are mapped uncached (kIOMapInhibitCache) after initial cache
  // clean+invalidate so adjacent 16B descriptors cannot clobber each other via
  // shared 64B dirty cachelines. Data buffers are 2 KiB-aligned cacheable DMA.
  uint8_t *txRingVirt = nullptr;
  uint8_t *rxRingVirt = nullptr;
  if (!allocContig(size_t(kTxDescCount) * sizeof(Desc), true, &txRingDesc, &txRingMap, &txRingVirt, &txRingPhys) ||
      !allocContig(size_t(kRxDescCount) * sizeof(Desc), true, &rxRingDesc, &rxRingMap, &rxRingVirt, &rxRingPhys) ||
      !allocContig(size_t(kTxDescCount) * kBufferStride, false, &txBufDesc, nullptr, &txBufVirt, &txBufPhys) ||
      !allocContig(size_t(kRxDescCount) * kBufferStride, false, &rxBufDesc, nullptr, &rxBufVirt, &rxBufPhys)) {
    RTL_LOG("OrinRtl8125: DMA ring/buffer allocation failed\n");
    releaseRtl8125();
    return false;
  }
  txDescs = reinterpret_cast<Desc *>(txRingVirt);
  rxDescs = reinterpret_cast<Desc *>(rxRingVirt);

  if (initRingState(&ring, kTxDescCount, kRxDescCount) != Status::Ok) {
    releaseRtl8125();
    return false;
  }
  initTxRing(txDescs, kTxDescCount);
  initRxRing(rxDescs, kRxDescCount, rxBufPhys, kBufferStride, kBufferStride);
  dmaFullBarrier();

  uint8_t fallback[6] = {};
  deriveFallbackMac(fallback);
  bool usedFallback = false;
  readMacAddress(regIo, address, fallback, &usedFallback);

  hwLock = IOLockAlloc();
  if (!hwLock) {
    releaseRtl8125();
    return false;
  }

  const Status st = initHardware(regIo, txRingPhys, rxRingPhys, address, promiscMode, multicastMode);
  if (st != Status::Ok) {
    RTL_LOG("OrinRtl8125: initHardware failed st=%u\n", static_cast<unsigned>(st));
    releaseRtl8125();
    return false;
  }

  const uint16_t phyStatus = nicRead16(&bar2Ctx, kRegPhyStatus);
  bool up = false;
  bool fd = false;
  uint64_t bps = 0;
  decodePhyLinkStatus(phyStatus, &up, &bps, &fd);
  hwActive = true;
  __atomic_store_n(&orin_rtl8125_active, 1U, __ATOMIC_RELEASE);
  __atomic_store_n(&orin_rtl8125_link_up, up ? 1U : 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&orin_rtl8125_speed_mbps, static_cast<uint32_t>(bps / 1000000ULL), __ATOMIC_RELEASE);

  RTL_LOG("OrinRtl8125: ready rev=0x%02x xid=0x%08x bar2=0x%llx mac=%02x:%02x:%02x:%02x:%02x:%02x%s link=%u %lluMbps\n",
          rev, txCfg, bar2Base,
          address[0], address[1], address[2], address[3], address[4], address[5],
          usedFallback ? "(fallback)" : "", up ? 1U : 0U, bps / 1000000ULL);
  return true;
}

void OrinEthernet::releaseRtl8125() {
  hwActive = false;
  __atomic_store_n(&orin_rtl8125_active, 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&orin_rtl8125_link_up, 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&orin_rtl8125_speed_mbps, 0U, __ATOMIC_RELEASE);
  if (bar2Ctx.base) {
    quiesceChip(regIo);
  }
  OSSafeReleaseNULL(txRingMap);
  OSSafeReleaseNULL(rxRingMap);
  OSSafeReleaseNULL(txRingDesc);
  OSSafeReleaseNULL(rxRingDesc);
  OSSafeReleaseNULL(txBufDesc);
  OSSafeReleaseNULL(rxBufDesc);
  txDescs = nullptr;
  rxDescs = nullptr;
  txBufVirt = nullptr;
  rxBufVirt = nullptr;
  txRingPhys = 0;
  rxRingPhys = 0;
  txBufPhys = 0;
  rxBufPhys = 0;
  if (hwLock) {
    IOLockFree(hwLock);
    hwLock = nullptr;
  }
  OSSafeReleaseNULL(bar2Map);
  OSSafeReleaseNULL(smmuMap);
  bar2Ctx = {};
}

void OrinEthernet::applyRxFilterLocked() {
  if (!hwActive || !bar2Ctx.base) return;
  const bool enabled = (__atomic_load_n(&orin_ethernet_enabled, __ATOMIC_ACQUIRE) != 0U);
  if (!enabled) {
    nicWrite32(&bar2Ctx, kRegRxConfig, nicRead32(&bar2Ctx, kRegRxConfig) & ~kRcrAcceptMask);
    return;
  }
  nicWrite32(&bar2Ctx, kRegMar4, multicastMode ? 0xffffffffU : 0U);
  nicWrite32(&bar2Ctx, kRegMar0, multicastMode ? 0xffffffffU : 0U);
  nicWrite32(&bar2Ctx, kRegRxConfig, buildRxConfig(promiscMode, multicastMode));
}

void OrinEthernet::updateLinkStatus(bool force) {
  if (!hwActive) return;
  const uint16_t phyStatus = nicRead16(&bar2Ctx, kRegPhyStatus);
  bool up = false;
  bool fd = false;
  uint64_t bps = 0;
  decodePhyLinkStatus(phyStatus, &up, &bps, &fd);
  if (!force && up == lastLinkUp && bps == lastLinkSpeedBps) return;
  lastLinkUp = up;
  lastLinkSpeedBps = bps;
  __atomic_store_n(&orin_rtl8125_link_up, up ? 1U : 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&orin_rtl8125_speed_mbps, static_cast<uint32_t>(bps / 1000000ULL), __ATOMIC_RELEASE);
  if (up) {
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, bps);
    RTL_LOG("OrinRtl8125: link up %lluMbps %s\n", bps / 1000000ULL, fd ? "FD" : "HD");
  } else {
    setLinkStatus(kIONetworkLinkValid, nullptr);
    RTL_LOG("OrinRtl8125: link down\n");
  }
}

void OrinEthernet::pollEntry(void *arg, wait_result_t) {
  static_cast<OrinEthernet *>(arg)->pollLoop();
  thread_terminate(current_thread());
}

void OrinEthernet::startPollThread() {
  if (__atomic_load_n(&pollStarted, __ATOMIC_ACQUIRE) != 0U) return;
  __atomic_store_n(&pollStopReq, 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&pollExited, 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&pollStarted, 1U, __ATOMIC_RELEASE);
  thread_t th = nullptr;
  if (kernel_thread_start(pollEntry, this, &th) == KERN_SUCCESS) {
    thread_deallocate(th);
  } else {
    __atomic_store_n(&pollStarted, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&pollExited, 1U, __ATOMIC_RELEASE);
    RTL_LOG("OrinRtl8125: failed to start poll thread\n");
  }
}

void OrinEthernet::stopPollThread() {
  if (__atomic_load_n(&pollStarted, __ATOMIC_ACQUIRE) == 0U) return;
  __atomic_store_n(&pollStopReq, 1U, __ATOMIC_RELEASE);
  uint64_t deadline = 0;
  clock_interval_to_deadline(kPollStopTimeoutMs, kMillisecondScale, &deadline);
  while (__atomic_load_n(&pollExited, __ATOMIC_ACQUIRE) == 0U && mach_absolute_time() < deadline) {
    IOSleep(1);
  }
  if (__atomic_load_n(&pollExited, __ATOMIC_ACQUIRE) != 0U) {
    __atomic_store_n(&pollStarted, 0U, __ATOMIC_RELEASE);
  }
}

void OrinEthernet::pollLoop() {
  uint32_t idleAccumMs = 0U;
  while (__atomic_load_n(&pollStopReq, __ATOMIC_ACQUIRE) == 0U &&
         __atomic_load_n(&orin_ethernet_enabled, __ATOMIC_ACQUIRE) != 0U) {
    bool worked = false;
    const uint32_t isr = nicRead32(&bar2Ctx, kRegIsr0);
    if (isr != 0U && isr != 0xffffffffU) {
      nicWrite32(&bar2Ctx, kRegIsr0, isr);
    }

    // Reclaim completed TX descriptors.
    if (hwLock) {
      IOLockLock(hwLock);
      const uint32_t reclaimed = reclaimTxDescs(txDescs, ring);
      if (reclaimed > 0U) {
        worked = true;
        if (shouldKickTxDoorbell(reclaimed, ring)) {
          nicWrite16(&bar2Ctx, kRegTpPoll, kTpPollQ0);
          dmaFullBarrier();
        }
      }
      IOLockUnlock(hwLock);
    }

    // Drain received RX descriptors and deliver via IONetworkInterface.
    uint32_t rxBatch = 0U;
    for (uint32_t i = 0; i < kRxDescCount; ++i) {
      const uint32_t slot = rxSlotIndex(ring, ring.rxCur);
      uint32_t frameLen = 0U;
      bool rxErr = false;
      if (!rxFrameInfo(rxDescs[slot], kBufferStride, &frameLen, &rxErr)) break;
      worked = true;
      uint8_t *slotBuf = rxBufVirt + size_t(slot) * kBufferStride;
      const uint64_t slotPhys = rxBufPhys + uint64_t(slot) * kBufferStride;

      if (rxErr) {
        __atomic_fetch_add(&orin_rtl8125_rx_errors, 1ULL, __ATOMIC_RELAXED);
      } else if (interface) {
        dcacheCleanInvalidateRange(slotBuf, kBufferStride);
        mbuf_t pkt = allocatePacket(frameLen);
        if (pkt) {
          if (mbuf_len(pkt) >= frameLen && mbuf_data(pkt)) {
            memcpy(mbuf_data(pkt), slotBuf, frameLen);
            mbuf_setlen(pkt, frameLen);
            mbuf_pkthdr_setlen(pkt, frameLen);
            interface->inputPacket(pkt, frameLen, IONetworkInterface::kInputOptionQueuePacket, nullptr);
            __atomic_fetch_add(&orin_rtl8125_rx_packets, 1ULL, __ATOMIC_RELAXED);
            ++rxBatch;
          } else if (mbuf_copyback(pkt, 0, frameLen, slotBuf, MBUF_DONTWAIT) == 0) {
            interface->inputPacket(pkt, frameLen, IONetworkInterface::kInputOptionQueuePacket, nullptr);
            __atomic_fetch_add(&orin_rtl8125_rx_packets, 1ULL, __ATOMIC_RELAXED);
            ++rxBatch;
          } else {
            freePacket(pkt);
            __atomic_fetch_add(&orin_rtl8125_rx_errors, 1ULL, __ATOMIC_RELAXED);
          }
        } else {
          __atomic_fetch_add(&orin_rtl8125_rx_errors, 1ULL, __ATOMIC_RELAXED);
        }
      }

      // Drop stale cachelines before giving the buffer back to the NIC.
      dcacheCleanInvalidateRange(slotBuf, kBufferStride);
      recycleRxDesc(rxDescs[slot], slot == kRxDescCount - 1U, slotPhys, kBufferStride);
      ring.rxCur += 1U;
    }
    if (rxBatch > 0U && interface) {
      interface->flushInputQueue();
    }

    const uint32_t sleepMs = worked ? kPollActiveMs : kPollIdleMs;
    if ((isr != 0xffffffffU && (isr & kIsrLinkChg)) || idleAccumMs >= kLinkCheckIntervalMs) {
      updateLinkStatus(false);
      idleAccumMs = 0U;
    } else {
      idleAccumMs += sleepMs;
    }
    IOSleep(sleepMs);
  }
  __atomic_store_n(&pollExited, 1U, __ATOMIC_RELEASE);
}

bool OrinEthernet::start(IOService *provider) {
  if (!IOEthernetController::start(provider)) return false;

  if (!initRtl8125()) {
    deriveFallbackMac(address);
    RTL_LOG("OrinRtl8125: falling back to virtual stub en0\n");
  }

  OSDictionary *media = OSDictionary::withCapacity(1);
  IONetworkMedium *autoMed = IONetworkMedium::medium(
      IOMediumType(kIOMediumEthernetAuto) | IOMediumType(kIOMediumOptionFullDuplex),
      hwActive ? 2500000000ULL : kStubLinkSpeedBps);
  const bool ok = media && autoMed && IONetworkMedium::addMedium(media, autoMed) && publishMediumDictionary(media);
  medium = ok ? IONetworkMedium::getMediumWithType(getMediumDictionary(), autoMed->getType()) : nullptr;
  OSSafeReleaseNULL(autoMed);
  OSSafeReleaseNULL(media);
  if (!ok || !medium || !setSelectedMedium(medium)) {
    releaseRtl8125();
    return false;
  }

  setProperty("IOBuiltin", true);
  if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&interface), false)) {
    releaseRtl8125();
    return false;
  }
  interface->setProperty("IOBuiltin", true);
  interface->registerService();
  RTL_LOG("OrinEthernet: en0 ready (%s), MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
          hwActive ? "RTL8125B" : "stub 1 Gbps",
          address[0], address[1], address[2], address[3], address[4], address[5]);
  return true;
}

IOReturn OrinEthernet::enable(IONetworkInterface *) {
  __atomic_store_n(&orin_ethernet_enabled, 1u, __ATOMIC_RELEASE);
  if (!hwActive) {
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, kStubLinkSpeedBps);
    return kIOReturnSuccess;
  }
  if (hwLock) {
    IOLockLock(hwLock);
    applyRxFilterLocked();
    IOLockUnlock(hwLock);
  }
  updateLinkStatus(true);
  startPollThread();
  return kIOReturnSuccess;
}

IOReturn OrinEthernet::disable(IONetworkInterface *) {
  __atomic_store_n(&orin_ethernet_enabled, 0u, __ATOMIC_RELEASE);
  if (hwActive) {
    stopPollThread();
    if (hwLock) {
      IOLockLock(hwLock);
      applyRxFilterLocked();
      IOLockUnlock(hwLock);
    }
    lastLinkUp = false;
    lastLinkSpeedBps = 0;
    __atomic_store_n(&orin_rtl8125_link_up, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&orin_rtl8125_speed_mbps, 0U, __ATOMIC_RELEASE);
  }
  setLinkStatus(kIONetworkLinkValid, nullptr);
  return kIOReturnSuccess;
}

UInt32 OrinEthernet::outputPacket(mbuf_t packet, void *) {
  if (!packet) return kIOReturnOutputSuccess;
  if (!hwActive || __atomic_load_n(&orin_ethernet_enabled, __ATOMIC_ACQUIRE) == 0U ||
      __atomic_load_n(&pollStopReq, __ATOMIC_ACQUIRE) != 0U) {
    __atomic_fetch_add(&orin_ethernet_tx_dropped, 1ULL, __ATOMIC_RELAXED);
    freePacket(packet);
    return kIOReturnOutputSuccess;
  }

  const size_t totalLen = mbuf_pkthdr_len(packet);
  if (totalLen == 0U || totalLen > kEthMaxWireNoFcs) {
    __atomic_fetch_add(&orin_rtl8125_tx_errors, 1ULL, __ATOMIC_RELAXED);
    freePacket(packet);
    return kIOReturnOutputDropped;
  }
  const uint32_t frameLen = static_cast<uint32_t>(totalLen);

  IOLockLock(hwLock);
  (void)reclaimTxDescs(txDescs, ring);
  uint32_t slot = 0U;
  uint32_t wireLen = 0U;
  const uint64_t nextPhys = txBufPhys + uint64_t(txSlotIndex(ring, ring.txCur)) * kBufferStride;
  const Status st = prepareTxDesc(txDescs, ring, nextPhys, frameLen, &slot, &wireLen);
  if (st != Status::Ok) {
    nicWrite16(&bar2Ctx, kRegTpPoll, kTpPollQ0);
    dmaFullBarrier();
    IOLockUnlock(hwLock);
    __atomic_fetch_add(&orin_ethernet_tx_dropped, 1ULL, __ATOMIC_RELAXED);
    freePacket(packet);
    return kIOReturnOutputDropped;
  }

  uint8_t *slotBuf = txBufVirt + size_t(slot) * kBufferStride;
  const errno_t err = mbuf_copydata(packet, 0, frameLen, slotBuf);
  if (err != 0) {
    txDescs[slot].opts1 = (slot == kTxDescCount - 1U) ? kDescRingEnd : 0U;
    txDescs[slot].opts2 = 0U;
    IOLockUnlock(hwLock);
    __atomic_fetch_add(&orin_rtl8125_tx_errors, 1ULL, __ATOMIC_RELAXED);
    freePacket(packet);
    return kIOReturnOutputDropped;
  }
  if (wireLen > frameLen) {
    bzero(slotBuf + frameLen, wireLen - frameLen);
  }
  dcacheCleanRange(slotBuf, wireLen);
  commitTxDesc(txDescs, ring, slot);
  nicWrite16(&bar2Ctx, kRegTpPoll, kTpPollQ0);
  dmaFullBarrier();
  IOLockUnlock(hwLock);

  __atomic_fetch_add(&orin_rtl8125_tx_packets, 1ULL, __ATOMIC_RELAXED);
  freePacket(packet);
  return kIOReturnOutputSuccess;
}

IOReturn OrinEthernet::setPromiscuousMode(bool active) {
  promiscMode = active;
  if (hwActive && hwLock) {
    IOLockLock(hwLock);
    applyRxFilterLocked();
    IOLockUnlock(hwLock);
  }
  return kIOReturnSuccess;
}

IOReturn OrinEthernet::setMulticastMode(bool active) {
  multicastMode = active;
  if (hwActive && hwLock) {
    IOLockLock(hwLock);
    applyRxFilterLocked();
    IOLockUnlock(hwLock);
  }
  return kIOReturnSuccess;
}

IOReturn OrinEthernet::setMulticastList(IOEthernetAddress *, UInt32 count) {
  if (hwActive && hwLock) {
    IOLockLock(hwLock);
    multicastMode = (count > 0U) || multicastMode;
    applyRxFilterLocked();
    IOLockUnlock(hwLock);
  }
  return kIOReturnSuccess;
}

void OrinEthernet::stop(IOService *provider) {
  __atomic_store_n(&orin_ethernet_enabled, 0u, __ATOMIC_RELEASE);
  if (hwActive) {
    stopPollThread();
  }
  if (interface) {
    detachInterface(interface);
    OSSafeReleaseNULL(interface);
  }
  if (!hwActive || __atomic_load_n(&pollStarted, __ATOMIC_ACQUIRE) == 0U) {
    releaseRtl8125();
  } else {
    RTL_LOG("OrinRtl8125: poll thread did not exit in time; skipping DMA free\n");
  }
  IOEthernetController::stop(provider);
}

namespace {

void worker(void *, wait_result_t) {
  const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IONetworkingFamily");
  if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) {
    orin_ethernet_state = -1;
    thread_terminate(current_thread());
    return;
  }
  void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
  if (!handle) {
    orin_ethernet_state = -2;
    thread_terminate(current_thread());
    return;
  }
  orin_ethernet_static_init();
  if (OSMetaClass::postModLoad(handle)) {
    orin_ethernet_state = -3;
    thread_terminate(current_thread());
    return;
  }
  OrinEthernet *controller = OSTypeAlloc(OrinEthernet);
  IOService *parent = IOService::getResourceService();
  bool attached = false;
  if (!controller || !controller->init(nullptr) || !parent) {
    orin_ethernet_state = -4;
  } else if (!(attached = controller->attach(parent))) {
    orin_ethernet_state = -5;
  } else if (!controller->start(parent)) {
    orin_ethernet_state = -6;
  } else {
    controller->registerService();
    controller->retain();
    orin_ethernet_controller = controller;
    orin_ethernet_state = 1;
  }
  if (orin_ethernet_state != 1) {
    if (attached) controller->detach(parent);
    RTL_LOG("OrinEthernet: not started (%d)\n", orin_ethernet_state);
  }
  OSSafeReleaseNULL(controller);
  thread_terminate(current_thread());
}

} // namespace

extern "C" void orin_ethernet_probe(void) {
  unsigned enabled = 0;
  if (!PE_parse_boot_argn("ethernet", &enabled, sizeof(enabled)) || enabled != 1u) return;
  thread_t thread = nullptr;
  if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) {
    thread_deallocate(thread);
  }
}
