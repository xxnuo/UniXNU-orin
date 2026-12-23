// SPDX-License-Identifier: BSD-2-Clause-Patent
// Late-registered AppleUSBXHCI subclass for Tegra234 XUSB (usb@3610000) on
// Jetson AGX Orin 64G (macos-27.3-26C5035r).
//
// Boot args:
//   orin-usb-probe=1       Read-only telemetry (ZERO MMIO writes, no IRQs, no kext load).
//   usb=1                  Full bring-up: SMMU SID 0x0e bypass, FPCI BAR0/BAR2/bus-master,
//                          Falcon mailbox (INTID 196), AppleUSBXHCI late registration,
//                          and synthetic nub wiring HCD MMIO + INTID 195.
//   orin-usb-smmu-bypass=0 Optional safety gate: refuse SMMU writes if firmware left
//                          stream 0x0e untranslated (default 1 when usb=1).
//   orin-usb-falc-khz=<n>  Optional nominal Falcon clock (kHz) reported to MBOX_CMD_*_FALC_CLOCK.
//
// Never panics if BPMP powergated XUSB, Falcon is unready, SMMU refuses, or kext load fails.

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOInterrupts.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>

#include "OrinUsbXhci.h"
#include "OriginalUsbXhciABI.h"
#include "TegraBpmp.h"

static_assert(sizeof(AppleUSBXHCI) == ORIN_USB_XHCI_SIZE,
              "AppleUSBXHCI instance size matches 26C5035r collection");

extern kmod_info_t g_kernel_kmod_info;
extern "C" void orin_usb_xhci_static_init(void) __asm__("__GLOBAL__sub_I_OrinUsbXhci.cpp");
extern "C" IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *),
                                      void *context, uint32_t *readback, uint64_t *router);
extern "C" IOReturn armcpu_spi_mask(uint32_t intid, bool masked);
extern "C" volatile uint32_t armdt_platform_pm_tree __attribute__((weak_import));

extern "C" {
volatile int orin_usb_state = 0;
volatile uint32_t orin_usb_cap_ver = 0;
volatile uint32_t orin_usb_hcsparams1 = 0;
volatile uint32_t orin_usb_falc_cpuctl = 0;
volatile uint32_t orin_usb_smmu_action = 0;
volatile uint32_t orin_usb_mbox_rx_count = 0;
volatile uint32_t orin_usb_mbox_tx_count = 0;
volatile uint32_t orin_usb_mbox_hang_count = 0;
volatile uint32_t orin_usb_xhci_irq_count = 0;
volatile uint32_t orin_usb_sec_polls = 0;
volatile uint32_t orin_usb_sec_progress = 0;
volatile uint32_t orin_usb_sec_drains = 0;
volatile uint32_t orin_usb_sec_ip_clears = 0;
volatile uint32_t orin_usb_sec_skips = 0;
volatile uint32_t orin_usb_db_cmd = 0;
volatile uint32_t orin_usb_db_ep = 0;
IOService *volatile orin_usb_xhci_controller = nullptr;
}

#define USB_LOG(fmt, ...)                     \
  do {                                        \
    kprintf("OrinUsbXhci: " fmt, ##__VA_ARGS__); \
    IOLog("OrinUsbXhci: " fmt, ##__VA_ARGS__);   \
  } while (0)

namespace {

using namespace orin_usb;

struct MmIoWindow {
  IODeviceMemory *mem = nullptr;
  IOMemoryMap *map = nullptr;
  volatile uint8_t *base = nullptr;
  size_t bytes = 0;

  bool open(uint64_t phys, uint64_t size) {
    mem = IODeviceMemory::withRange(phys, size);
    if (!mem) return false;
    map = mem->map(kIOMapInhibitCache);
    if (!map) {
      OSSafeReleaseNULL(mem);
      return false;
    }
    base = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    bytes = static_cast<size_t>(size);
    return base != nullptr;
  }

  void close() {
    base = nullptr;
    bytes = 0;
    OSSafeReleaseNULL(map);
    OSSafeReleaseNULL(mem);
  }

  MmioIo io() {
    MmioIo ctx = {};
    ctx.cookie = this;
    ctx.registerBytes = bytes;
    ctx.read32 = read32Fn;
    ctx.write32 = write32Fn;
    ctx.barrier = barrierFn;
    return ctx;
  }

  static int read32Fn(void *cookie, size_t offset, uint32_t *out) {
    auto *w = static_cast<MmIoWindow *>(cookie);
    if (!w || !w->base || !out || offset > w->bytes - 4U || (offset & 3U)) return -1;
    *out = *reinterpret_cast<volatile uint32_t *>(w->base + offset);
    return 0;
  }

  static int write32Fn(void *cookie, size_t offset, uint32_t value) {
    auto *w = static_cast<MmIoWindow *>(cookie);
    if (!w || !w->base || offset > w->bytes - 4U || (offset & 3U)) return -1;
    *reinterpret_cast<volatile uint32_t *>(w->base + offset) = value;
    fullBarrier();
    return 0;
  }

  static int barrierFn(void *) {
    fullBarrier();
    return 0;
  }
};

struct MboxContext {
  MmIoWindow bar2;
  uint32_t falconClockKhz = 0;
  volatile uint32_t stop = 0;
  volatile uint32_t pending = 0;
  volatile uint32_t spiAttached = 0;
  volatile uint32_t waitEvent = 0;
  volatile uint32_t exited = 0;
};

MboxContext gMbox;

struct WorkerArgs {
  bool enableHost;
  bool allowSmmuBypass;
  bool initPadctl;
  bool pgReset;
  bool enableBtGpio;
  bool runSelftest;
  bool verboseDiag;
  uint32_t falconClockKhz;
};

WorkerArgs gArgs;

void dmaCleanInv(const void *ptr, size_t len) {
#if defined(__aarch64__)
  uintptr_t addr = reinterpret_cast<uintptr_t>(ptr) & ~uintptr_t(63U);
  const uintptr_t end = reinterpret_cast<uintptr_t>(ptr) + len;
  for (; addr < end; addr += 64U) {
    __asm__ volatile("dc civac, %0" : : "r"(addr) : "memory");
  }
  __asm__ volatile("dsb sy" : : : "memory");
#else
  (void)ptr;
  (void)len;
#endif
}

void delayUsCallback(void *, uint32_t us) {
  IODelay(us);
}

// Inspect PH.04 (VDD_3V3_PCIE) read-only and, when enableWrite is true,
// configure spi5_mosi_pac2 pinmux + drive PAC.02 (bluetooth_en) HIGH so the
// onboard M.2 Key-E Realtek RTL8852BE USB Bluetooth radio (13d3:3570) powers
// up on usb2-1 (xHCI port[6]). Strictly read-only when enableWrite is false.
void configureBluetoothEnableGpio(bool enableWrite) {
  MmIoWindow gpioSec, gpioCtrl, pinmux;
  if (!gpioSec.open(kTegraGpioMainSecBase, kTegraGpioMainSecSize) ||
      !gpioCtrl.open(kTegraGpioMainBase, kTegraGpioMainSize) ||
      !pinmux.open(kTegraPinmuxPac2PageBase, kTegraPinmuxPac2PageSize)) {
    USB_LOG("bt_en gpio/pinmux map failed\n");
    gpioSec.close();
    gpioCtrl.close();
    pinmux.close();
    return;
  }

  TegraGpioState pcie3v3 = {};
  const Status pcieSt = readTegraGpioState(
      gpioSec.io(), gpioCtrl.io(), kPcie3v3GpioBank, kPcie3v3GpioPort, kPcie3v3GpioPin, &pcie3v3);
  USB_LOG("vdd_3v3_pcie(PH.04) st=%u acc=%u en=0x%x octl=0x%x oval=0x%x in=%u\n",
          static_cast<unsigned>(pcieSt), pcie3v3.accessible ? 1U : 0U,
          pcie3v3.enCfg, pcie3v3.outCtrl, pcie3v3.outVal, pcie3v3.input & 1U);

  uint32_t pmxBefore = 0U;
  const bool pmxOk = (MmIoWindow::read32Fn(&pinmux, kTegraPinmuxPac2Offset, &pmxBefore) == 0);
  if (!enableWrite) {
    TegraGpioState btRo = {};
    const Status btSt = readTegraGpioState(
        gpioSec.io(), gpioCtrl.io(), kBtEnGpioBank, kBtEnGpioPort, kBtEnGpioPin, &btRo);
    USB_LOG("bt_en(PAC.02) ro st=%u acc=%u pmx=0x%x vm=0x%x scr=0x%x en=0x%x octl=0x%x oval=0x%x in=%u\n",
            static_cast<unsigned>(btSt), btRo.accessible ? 1U : 0U,
            pmxOk ? pmxBefore : 0xffffffffU, btRo.vm, btRo.scr,
            btRo.enCfg, btRo.outCtrl, btRo.outVal, btRo.input & 1U);
    gpioSec.close();
    gpioCtrl.close();
    pinmux.close();
    return;
  }

  uint32_t pmxAfter = pmxBefore;
  if (pmxOk && pmxBefore != 0xffffffffU) {
    const uint32_t desiredPmx = planPinmuxGpioOutput(pmxBefore);
    if (desiredPmx != pmxBefore) {
      MmIoWindow::write32Fn(&pinmux, kTegraPinmuxPac2Offset, desiredPmx);
      MmIoWindow::read32Fn(&pinmux, kTegraPinmuxPac2Offset, &pmxAfter);
    }
  }

  TegraGpioState btBefore = {}, btAfter = {};
  const Status btSt = enableTegraGpioOutputHigh(
      gpioSec.io(), gpioCtrl.io(), kBtEnGpioBank, kBtEnGpioPort, kBtEnGpioPin,
      &btBefore, &btAfter);
  USB_LOG("bt_en(PAC.02) set-hi st=%u pmx=0x%x->0x%x vm=0x%x scr=0x%x en=0x%x->0x%x octl=0x%x->0x%x oval=0x%x->0x%x in=%u->%u\n",
          static_cast<unsigned>(btSt), pmxBefore, pmxAfter,
          btBefore.vm, btBefore.scr,
          btBefore.enCfg, btAfter.enCfg,
          btBefore.outCtrl, btAfter.outCtrl,
          btBefore.outVal, btAfter.outVal,
          btBefore.input & 1U, btAfter.input & 1U);

  gpioSec.close();
  gpioCtrl.close();
  pinmux.close();
}

bool setUsb2TrkClock(bool enable) {
  MmIoWindow hsp, tx, rx;
  if (!hsp.open(TEGRA234_HSP_TOP0_PHYS, TEGRA234_HSP_TOP0_SIZE) ||
      !tx.open(TEGRA234_BPMP_SHMEM_TX_PHYS, TEGRA234_BPMP_SHMEM_TX_SIZE) ||
      !rx.open(TEGRA234_BPMP_SHMEM_RX_PHYS, TEGRA234_BPMP_SHMEM_RX_SIZE)) {
    hsp.close();
    tx.close();
    rx.close();
    return false;
  }
  tegra_bpmp_t bpmp = {};
  int rc = -1;
  if (tegra_bpmp_init(&bpmp, hsp.base, TEGRA234_HSP_TOP0_SIZE,
                      tx.base, rx.base, delayUsCallback, nullptr) == 0) {
    const uint32_t txSt = *reinterpret_cast<volatile uint32_t *>(bpmp.tx_queue + 4U);
    if (txSt == TEGRA_IVC_STATE_ESTABLISHED) bpmp.synced = 1U;
    uint32_t reply = 0U;
    if (tegra_bpmp_ping(&bpmp, 0x00555342U, &reply) == 0 ||
        (tegra_bpmp_channel_sync(&bpmp, 500000U) == 0 &&
         tegra_bpmp_ping(&bpmp, 0x00555342U, &reply) == 0)) {
      rc = enable ? tegra_bpmp_clk_enable(&bpmp, kClkUsb2Trk)
                  : tegra_bpmp_clk_disable(&bpmp, kClkUsb2Trk);
    }
  }
  hsp.close();
  tx.close();
  rx.close();
  return rc == 0;
}

bool ensureXusbPoweredAndClocked(uint32_t *outFalconKhz) {
  MmIoWindow hsp, tx, rx;
  if (!hsp.open(TEGRA234_HSP_TOP0_PHYS, TEGRA234_HSP_TOP0_SIZE) ||
      !tx.open(TEGRA234_BPMP_SHMEM_TX_PHYS, TEGRA234_BPMP_SHMEM_TX_SIZE) ||
      !rx.open(TEGRA234_BPMP_SHMEM_RX_PHYS, TEGRA234_BPMP_SHMEM_RX_SIZE)) {
    USB_LOG("BPMP MMIO map failed\n");
    hsp.close();
    tx.close();
    rx.close();
    return false;
  }

  tegra_bpmp_t bpmp = {};
  if (tegra_bpmp_init(&bpmp, hsp.base, TEGRA234_HSP_TOP0_SIZE,
                      tx.base, rx.base, delayUsCallback, nullptr) != 0) {
    USB_LOG("tegra_bpmp_init failed\n");
    hsp.close();
    tx.close();
    rx.close();
    return false;
  }

  // Reuse channel 3 if already established; global spinlock lives in TegraBpmp.c.
  const uint32_t txSt = *reinterpret_cast<volatile uint32_t *>(bpmp.tx_queue + 4U);
  if (txSt == TEGRA_IVC_STATE_ESTABLISHED) {
    bpmp.synced = 1U;
  }
  uint32_t reply = 0U;
  if (tegra_bpmp_ping(&bpmp, 0x00555342U, &reply) != 0) {
    if (tegra_bpmp_channel_sync(&bpmp, 500000U) != 0 ||
        tegra_bpmp_ping(&bpmp, 0x00555342U, &reply) != 0) {
      USB_LOG("BPMP ping failed\n");
      hsp.close();
      tx.close();
      rx.close();
      return false;
    }
  }

  uint32_t xusbaBefore = 0U, xusbcBefore = 0U;
  const int preA = tegra_bpmp_pg_get_state(&bpmp, kPdXusba, &xusbaBefore);
  const int preC = tegra_bpmp_pg_get_state(&bpmp, kPdXusbc, &xusbcBefore);
  USB_LOG("BPMP pd before xusba=%u(rc=%d) xusbc=%u(rc=%d)\n",
          xusbaBefore, preA, xusbcBefore, preC);

  // Follow xhci-tegra.c order: enable clocks (keeping usb2_trk OFF outside bias
  // tracking), deassert padctl reset, unpowergate XUSBA (10) then XUSBC (12),
  // and retry any clock that required the power domain to be online first.
  static constexpr uint32_t kClks[] = {
      kClkPllE, kClkXusbCoreHost, kClkXusbCoreSs, kClkXusbFalcon,
      kClkXusbFs, kClkXusbSs, kClkUtmipPll, kClkClkM,
  };
  int clkRc[sizeof(kClks) / sizeof(kClks[0])] = {};
  for (size_t i = 0; i < sizeof(kClks) / sizeof(kClks[0]); ++i) {
    clkRc[i] = tegra_bpmp_clk_enable(&bpmp, kClks[i]);
  }
  const int rstRc = tegra_bpmp_reset_deassert(&bpmp, kResetXusbPadctl);

  int setA = 0, setC = 0;
  if (preA != 0 || xusbaBefore != BPMP_PG_STATE_ON) {
    setA = tegra_bpmp_pg_set_state(&bpmp, kPdXusba, BPMP_PG_STATE_ON);
  }
  if (preC != 0 || xusbcBefore != BPMP_PG_STATE_ON) {
    setC = tegra_bpmp_pg_set_state(&bpmp, kPdXusbc, BPMP_PG_STATE_ON);
  }
  IODelay(100);

  for (size_t i = 0; i < sizeof(kClks) / sizeof(kClks[0]); ++i) {
    if (clkRc[i] != 0) {
      clkRc[i] = tegra_bpmp_clk_enable(&bpmp, kClks[i]);
    }
  }

  int trkOffRc = 0;
  if (xusbaBefore == BPMP_PG_STATE_ON && xusbcBefore == BPMP_PG_STATE_ON) {
    trkOffRc = tegra_bpmp_clk_disable(&bpmp, kClkUsb2Trk);
  }

  int64_t falcHz = -1, fsHz = -1, hostHz = -1, plluHz = -1;
  if (tegra_bpmp_clk_get_rate(&bpmp, kClkXusbFalcon, &falcHz) != 0) falcHz = -1;
  if (tegra_bpmp_clk_get_rate(&bpmp, kClkXusbFs, &fsHz) != 0) fsHz = -1;
  if (tegra_bpmp_clk_get_rate(&bpmp, kClkXusbCoreHost, &hostHz) != 0) hostHz = -1;
  if (tegra_bpmp_clk_get_rate(&bpmp, kClkUtmipPll, &plluHz) != 0) plluHz = -1;
  if (outFalconKhz) {
    *outFalconKhz = (falcHz > 0) ? uint32_t(falcHz / 1000) : kDefaultFalconClockKhz;
  }

  uint32_t xusba = 0U, xusbc = 0U;
  const int rcA = tegra_bpmp_pg_get_state(&bpmp, kPdXusba, &xusba);
  const int rcC = tegra_bpmp_pg_get_state(&bpmp, kPdXusbc, &xusbc);
  hsp.close();
  tx.close();
  rx.close();

  USB_LOG("BPMP clk(plle=%d host=%d ss=%d falc=%d fs=%d ss_src=%d pllu=%d m=%d trk_off=%d) rst=%d set=(%d,%d)\n",
          clkRc[0], clkRc[1], clkRc[2], clkRc[3], clkRc[4], clkRc[5], clkRc[6], clkRc[7],
          trkOffRc, rstRc, setA, setC);
  USB_LOG("BPMP rates(Hz) falc=%lld fs=%lld host=%lld pllu=%lld\n",
          static_cast<long long>(falcHz), static_cast<long long>(fsHz),
          static_cast<long long>(hostHz), static_cast<long long>(plluHz));
  USB_LOG("BPMP pd after power-on xusba=%u xusbc=%u\n", xusba, xusbc);
  if (rcA != 0 || rcC != 0) {
    USB_LOG("BPMP pg_get_state failed (rcA=%d rcC=%d)\n", rcA, rcC);
    return false;
  }
  return (xusba == BPMP_PG_STATE_ON && xusbc == BPMP_PG_STATE_ON);
}

// Match NVIDIA UEFI (XhciControllerDxe.c:384-401) and Linux (xhci-tegra.c):
// power-cycle XUSBC/XUSBA OFF -> ON so Falcon IFR 80.05 starts from clean state.
// Caller MUST close/not access HCD, FPCI, and BAR2 MMIO while domains are OFF.
bool powerCycleXusbDomains() {
  MmIoWindow hsp, tx, rx;
  if (!hsp.open(TEGRA234_HSP_TOP0_PHYS, TEGRA234_HSP_TOP0_SIZE) ||
      !tx.open(TEGRA234_BPMP_SHMEM_TX_PHYS, TEGRA234_BPMP_SHMEM_TX_SIZE) ||
      !rx.open(TEGRA234_BPMP_SHMEM_RX_PHYS, TEGRA234_BPMP_SHMEM_RX_SIZE)) {
    hsp.close();
    tx.close();
    rx.close();
    return false;
  }
  tegra_bpmp_t bpmp = {};
  if (tegra_bpmp_init(&bpmp, hsp.base, TEGRA234_HSP_TOP0_SIZE,
                      tx.base, rx.base, delayUsCallback, nullptr) != 0) {
    hsp.close();
    tx.close();
    rx.close();
    return false;
  }
  const uint32_t txSt = *reinterpret_cast<volatile uint32_t *>(bpmp.tx_queue + 4U);
  if (txSt == TEGRA_IVC_STATE_ESTABLISHED) bpmp.synced = 1U;
  uint32_t reply = 0U;
  if (tegra_bpmp_ping(&bpmp, 0x00555342U, &reply) != 0 &&
      (tegra_bpmp_channel_sync(&bpmp, 500000U) != 0 ||
       tegra_bpmp_ping(&bpmp, 0x00555342U, &reply) != 0)) {
    hsp.close();
    tx.close();
    rx.close();
    return false;
  }

  const int offC = tegra_bpmp_pg_set_state(&bpmp, kPdXusbc, BPMP_PG_STATE_OFF);
  const int offA = tegra_bpmp_pg_set_state(&bpmp, kPdXusba, BPMP_PG_STATE_OFF);
  IODelay(2000);
  const int onA = tegra_bpmp_pg_set_state(&bpmp, kPdXusba, BPMP_PG_STATE_ON);
  const int onC = tegra_bpmp_pg_set_state(&bpmp, kPdXusbc, BPMP_PG_STATE_ON);
  IODelay(2000);

  static constexpr uint32_t kClks[] = {
      kClkPllE, kClkXusbCoreHost, kClkXusbCoreSs, kClkXusbFalcon,
      kClkXusbFs, kClkXusbSs, kClkUtmipPll, kClkClkM,
  };
  for (size_t i = 0; i < sizeof(kClks) / sizeof(kClks[0]); ++i) {
    (void)tegra_bpmp_clk_enable(&bpmp, kClks[i]);
  }
  (void)tegra_bpmp_clk_disable(&bpmp, kClkUsb2Trk);
  (void)tegra_bpmp_reset_deassert(&bpmp, kResetXusbPadctl);

  uint32_t xusba = 0U, xusbc = 0U;
  const int rcA = tegra_bpmp_pg_get_state(&bpmp, kPdXusba, &xusba);
  const int rcC = tegra_bpmp_pg_get_state(&bpmp, kPdXusbc, &xusbc);
  hsp.close();
  tx.close();
  rx.close();
  USB_LOG("BPMP pg-cycle ok (xusba=%u xusbc=%u off=(%d,%d) on=(%d,%d))\n",
          xusba, xusbc, offC, offA, onA, onC);
  return rcA == 0 && rcC == 0 &&
         xusba == BPMP_PG_STATE_ON && xusbc == BPMP_PG_STATE_ON;
}

void applyPadctlHostInit(MmIoWindow &padctl, const PadctlSnapshot &snap) {
  const PadctlHostPlan plan = planPadctlHostInit(snap);
  if (!plan.writeMux && !plan.writeU2Cap && !plan.writeSsCap &&
      !plan.powerOnBias && plan.powerOnU2Mask == 0U &&
      plan.powerOnVregMask == 0U && plan.unclampSsMask == 0U) {
    USB_LOG("padctl host lanes already active\n");
    return;
  }
  MmioIo io = padctl.io();
  if (plan.writeMux) io.write32(io.cookie, kPadctlUsb2PadMux, plan.usb2PadMux);
  if (plan.writeU2Cap) io.write32(io.cookie, kPadctlUsb2PortCap, plan.usb2PortCap);
  if (plan.writeSsCap) io.write32(io.cookie, kPadctlSsPortCap, plan.ssPortCap);

  if (plan.powerOnBias) {
    setUsb2TrkClock(true);
    uint32_t c1 = snap.biasCtl1;
    c1 = (c1 & ~(kPadctlBiasTrkStartMask | kPadctlBiasTrkDoneMask)) |
         (0x1eU << kPadctlBiasTrkStartShift) | (0x0aU << kPadctlBiasTrkDoneShift);
    io.write32(io.cookie, kPadctlUsb2BiasCtl1, c1);
    uint32_t c0 = (snap.biasCtl0 & ~(kPadctlBiasPadPd | kPadctlBiasDisconMask)) |
                  (7U << kPadctlBiasDisconShift);
    io.write32(io.cookie, kPadctlUsb2BiasCtl0, c0);
    IODelay(1);
    c1 &= ~kPadctlBiasPdTrk;
    io.write32(io.cookie, kPadctlUsb2BiasCtl1, c1);
    for (uint32_t i = 0; i < 200U; ++i) {
      uint32_t rb = 0U;
      if (io.read32(io.cookie, kPadctlUsb2BiasCtl1, &rb) == 0 && (rb & kPadctlBiasTrkCompleted)) {
        io.write32(io.cookie, kPadctlUsb2BiasCtl1, rb | kPadctlBiasTrkCompleted);
        break;
      }
      IODelay(1);
    }
    uint32_t c2 = snap.biasCtl2 & ~(kPadctlBiasTrkHwMode | kPadctlBiasCyaTrkOnIdle);
    io.write32(io.cookie, kPadctlUsb2BiasCtl2, c2);
    setUsb2TrkClock(false);
  }

  for (uint32_t i = 0; i < kPadctlPortCount; ++i) {
    if (plan.powerOnU2Mask & (1U << i)) {
      uint32_t o0 = (snap.otgCtl0[i] & ~(kPadctlUsb2OtgPd | kPadctlUsb2OtgPdZi)) |
                    kPadctlUsb2OtgTermSel;
      if ((o0 & (kPadctlUsb2OtgLsFslewMask | kPadctlUsb2OtgLsRslewMask)) == 0U) {
        o0 |= kPadctlUsb2OtgLsSlew6;
      }
      const uint32_t o1 = snap.otgCtl1[i] & ~kPadctlUsb2OtgPdDr;
      io.write32(io.cookie, padctlUsb2OtgCtl0(i), o0);
      io.write32(io.cookie, padctlUsb2OtgCtl1(i), o1);
    }
    if (plan.powerOnVregMask & (1U << i)) {
      const uint32_t b1 =
          (snap.batChrgCtl1[i] &
           ~(kPadctlBatChrgPdVreg | kPadctlBatChrgVregLevMask | kPadctlBatChrgVregDirMask)) |
          kPadctlBatChrgVregDirOut | kPadctlBatChrgVregLev2A;
      io.write32(io.cookie, padctlUsb2BatChrgOtgCtl1(i), b1);
    }
  }

  uint32_t elpg1 = snap.elpgProgram1;
  for (uint32_t j = 0; j < kPadctlPortCount; ++j) {
    if (plan.unclampSsMask & (1U << j)) {
      elpg1 &= ~padctlSsElpgVcoreDown(j);
      io.write32(io.cookie, kPadctlElpgProgram1, elpg1);
      IODelay(100);
      elpg1 &= ~padctlSsElpgClampEnEarly(j);
      io.write32(io.cookie, kPadctlElpgProgram1, elpg1);
      IODelay(100);
      elpg1 &= ~padctlSsElpgClampEn(j);
      io.write32(io.cookie, kPadctlElpgProgram1, elpg1);
    }
  }
  USB_LOG("padctl host init mux=%u u2cap=%u sscap=%u bias=%u u2=0x%x vreg=0x%x ss=0x%x\n",
          plan.writeMux ? 1U : 0U, plan.writeU2Cap ? 1U : 0U, plan.writeSsCap ? 1U : 0U,
          plan.powerOnBias ? 1U : 0U, plan.powerOnU2Mask, plan.powerOnVregMask,
          plan.unclampSsMask);
}

void restorePadctlHostSnapshot(MmIoWindow &padctl, const PadctlSnapshot &saved) {
  MmIoWindow unusedAo;
  PadctlSnapshot cur = {};
  if (readPadctlSnapshot(padctl.io(), unusedAo.io(), &cur) != Status::Ok) return;
  MmioIo io = padctl.io();
  uint32_t restored = 0U;
  auto restoreIfDiff = [&](size_t off, uint32_t curVal, uint32_t savedVal) {
    if (curVal != savedVal) {
      io.write32(io.cookie, off, savedVal);
      ++restored;
    }
  };
  restoreIfDiff(kPadctlUsb2PadMux, cur.usb2PadMux, saved.usb2PadMux);
  restoreIfDiff(kPadctlUsb2PortCap, cur.usb2PortCap, saved.usb2PortCap);
  restoreIfDiff(kPadctlSsPortCap, cur.ssPortCap, saved.ssPortCap);
  restoreIfDiff(kPadctlElpgProgram, cur.elpgProgram, saved.elpgProgram);
  restoreIfDiff(kPadctlElpgProgram1, cur.elpgProgram1, saved.elpgProgram1);
  restoreIfDiff(kPadctlSsPortCfg, cur.ssPortCfg, saved.ssPortCfg);
  restoreIfDiff(kPadctlUsb2BiasCtl0, cur.biasCtl0, saved.biasCtl0);
  restoreIfDiff(kPadctlUsb2BiasCtl1, cur.biasCtl1, saved.biasCtl1);
  restoreIfDiff(kPadctlUsb2BiasCtl2, cur.biasCtl2, saved.biasCtl2);
  restoreIfDiff(kPadctlUsb2VbusId, cur.vbusId, saved.vbusId);
  for (uint32_t i = 1U; i < kPadctlPortCount; ++i) {
    restoreIfDiff(padctlUsb2BatChrgOtgCtl1(i), cur.batChrgCtl1[i], saved.batChrgCtl1[i]);
    restoreIfDiff(padctlUsb2OtgCtl0(i), cur.otgCtl0[i], saved.otgCtl0[i]);
    restoreIfDiff(padctlUsb2OtgCtl1(i), cur.otgCtl1[i], saved.otgCtl1[i]);
    restoreIfDiff(padctlUsb2OtgCtl3(i), cur.otgCtl3[i], saved.otgCtl3[i]);
  }
  if (restored != 0U) {
    USB_LOG("padctl restored %u regs after pg-cycle\n", restored);
  }
  if (readPadctlSnapshot(padctl.io(), unusedAo.io(), &cur) == Status::Ok) {
    applyPadctlHostInit(padctl, cur);
  } else {
    applyPadctlHostInit(padctl, saved);
  }
}

void programFpciAndWaitFalcon(MmIoWindow &fpci, MmIoWindow &hcd,
                              XhciSnapshot *xhciOut, bool *outReady, uint32_t *outSts) {
  uint32_t cfg1 = 0, cfg4 = 0, cfg7 = 0, axiCfg = 0;
  MmIoWindow::read32Fn(&fpci, kFpciCfg1, &cfg1);
  MmIoWindow::read32Fn(&fpci, kFpciCfg4, &cfg4);
  MmIoWindow::read32Fn(&fpci, kFpciCfg7, &cfg7);
  MmIoWindow::read32Fn(&fpci, kFpciCfgAxiCfg, &axiCfg);
  const FpciConfigPlan fplan =
      planFpciConfig(cfg1, cfg4, cfg7, kXusbHcdBase, kXusbBar2Base, axiCfg);
  if (fplan.writeCfg4) MmIoWindow::write32Fn(&fpci, kFpciCfg4, fplan.cfg4Value);
  if (fplan.writeCfg7) MmIoWindow::write32Fn(&fpci, kFpciCfg7, fplan.cfg7Value);
  if (fplan.writeCfg4 || fplan.writeCfg7) IODelay(200);
  if (fplan.writeAxiCfg) {
    MmIoWindow::write32Fn(&fpci, kFpciCfgAxiCfg, fplan.axiCfgValue);
    IODelay(100);
  }
  if (fplan.writeCfg1) MmIoWindow::write32Fn(&fpci, kFpciCfg1, fplan.cfg1Value);

  bool snapOk = false;
  for (uint32_t i = 0; i < 200U && !snapOk; ++i) {
    snapOk = (readXhciSnapshot(hcd.io(), xhciOut) == Status::Ok);
    if (!snapOk) IOSleep(1);
  }
  uint32_t sts = 0xffffffffU;
  bool ready = false;
  if (snapOk) {
    const size_t opBase = xhciOut->cap.capLength;
    for (uint32_t i = 0; i < 200U; ++i) {
      if (MmIoWindow::read32Fn(&hcd, opBase + kXhciOpUsbSts, &sts) == 0 &&
          (sts & kXhciStsCnr) == 0U && sts != 0xffffffffU) {
        ready = true;
        break;
      }
      IOSleep(1);
    }
    if (ready) {
      (void)readXhciSnapshot(hcd.io(), xhciOut);
    }
  }
  if (outReady) *outReady = ready;
  if (outSts) *outSts = sts;
}

void dumpInterrupterEvents(const char *tag, uint64_t erstba, uint32_t maxPrint) {
  if (erstba == 0ULL || (erstba & 0x3fULL) != 0ULL) return;
  const uint64_t erstPage = erstba & ~0x3fffULL;
  const size_t erstOff = static_cast<size_t>(erstba & 0x3fffULL);
  const uint64_t erstLen = (erstOff + 64U <= 0x4000U) ? 0x4000ULL : 0x8000ULL;
  uint64_t ringBase = 0ULL;
  uint32_t ringSize = 0U;
  if (IODeviceMemory *em = IODeviceMemory::withRange(erstPage, erstLen)) {
    if (IOMemoryMap *emm = em->map(kIOMapWriteCombineCache)) {
      const auto *base = reinterpret_cast<const uint8_t *>(emm->getVirtualAddress()) + erstOff;
      dmaCleanInv(base, 16U);
      ringBase = *reinterpret_cast<const volatile uint64_t *>(base + 0U);
      ringSize = *reinterpret_cast<const volatile uint32_t *>(base + 8U);
      emm->release();
    }
    em->release();
  }
  USB_LOG("post %s erst ring=0x%llx sz=%u\n",
          tag, static_cast<unsigned long long>(ringBase), ringSize);
  if (ringBase == 0ULL || (ringBase & 0x3fULL) != 0ULL || ringSize == 0U) return;
  const uint32_t scan = ringSize < 128U ? ringSize : 128U;
  const size_t scanBytes = size_t(scan) * 16U;
  const uint64_t ringPage = ringBase & ~0x3fffULL;
  const size_t ringOff = static_cast<size_t>(ringBase & 0x3fffULL);
  const uint64_t ringLen = (ringOff + scanBytes + 0x3fffULL) & ~0x3fffULL;
  if (IODeviceMemory *rm = IODeviceMemory::withRange(ringPage, ringLen)) {
    if (IOMemoryMap *rmm = rm->map(kIOMapWriteCombineCache)) {
      const auto *trbs = reinterpret_cast<const uint8_t *>(rmm->getVirtualAddress()) + ringOff;
      dmaCleanInv(trbs, scanBytes);
      uint32_t printed = 0U;
      for (uint32_t i = 0U; i < scan && printed < maxPrint; ++i) {
        const auto *dw = reinterpret_cast<const volatile uint32_t *>(trbs + size_t(i) * 16U);
        const uint32_t d0 = dw[0], d1 = dw[1], d2 = dw[2], d3 = dw[3];
        if (d0 == 0U && d1 == 0U && d2 == 0U && d3 == 0U) continue;
        const uint64_t ptr = uint64_t(d0) | (uint64_t(d1) << 32);
        USB_LOG("post %s ev[%u] ptr=0x%llx sts=0x%08x(cc=%u rem=%u) info=0x%08x\n",
                tag, i, static_cast<unsigned long long>(ptr),
                d2, (d2 >> 24) & 0xffU, d2 & 0xffffffU, d3);
        ++printed;
      }
      if (printed == 0U) USB_LOG("post %s ring all zero\n", tag);
      rmm->release();
    }
    rm->release();
  }
}

void dumpDcbaaContexts(uint64_t dcbaap, uint32_t maxSlots, uint32_t csz) {
  if (dcbaap == 0ULL || (dcbaap & 0x3fULL) != 0ULL) return;
  const uint32_t limit = (maxSlots != 0U && maxSlots <= 36U) ? maxSlots : 36U;
  const uint64_t page = dcbaap & ~0x3fffULL;
  const size_t off = static_cast<size_t>(dcbaap & 0x3fffULL);
  const uint64_t len = (off + 512U <= 0x4000U) ? 0x4000ULL : 0x8000ULL;
  if (IODeviceMemory *dm = IODeviceMemory::withRange(page, len)) {
    if (IOMemoryMap *mm = dm->map(kIOMapWriteCombineCache)) {
      const auto *base = reinterpret_cast<const uint8_t *>(mm->getVirtualAddress()) + off;
      dmaCleanInv(base, 512U);
      const auto *entries = reinterpret_cast<const volatile uint64_t *>(base);
      uint32_t logged = 0U;
      for (uint32_t slot = 1U; slot <= limit && logged < 4U; ++slot) {
        const uint64_t ctxPhys = entries[slot];
        if (ctxPhys == 0ULL || (ctxPhys & 0x3fULL) != 0ULL) continue;
        ++logged;
        const uint64_t cPage = ctxPhys & ~0x3fffULL;
        const size_t cOff = static_cast<size_t>(ctxPhys & 0x3fffULL);
        const uint64_t cLen = (cOff + 256U <= 0x4000U) ? 0x4000ULL : 0x8000ULL;
        if (IODeviceMemory *cm = IODeviceMemory::withRange(cPage, cLen)) {
          if (IOMemoryMap *cmm = cm->map(kIOMapWriteCombineCache)) {
            const auto *cbufPtr =
                reinterpret_cast<const uint8_t *>(cmm->getVirtualAddress()) + cOff;
            dmaCleanInv(cbufPtr, 256U);
            const auto *cbuf = reinterpret_cast<const volatile uint32_t *>(cbufPtr);
            const size_t ep0Dw = csz ? 16U : 8U;
            USB_LOG("post slot=%u ctx@0x%llx slotCtx=[0x%08x 0x%08x 0x%08x 0x%08x] ep0Ctx=[0x%08x 0x%08x 0x%08x 0x%08x 0x%08x]\n",
                    slot, static_cast<unsigned long long>(ctxPhys),
                    cbuf[0], cbuf[1], cbuf[2], cbuf[3],
                    cbuf[ep0Dw + 0U], cbuf[ep0Dw + 1U], cbuf[ep0Dw + 2U],
                    cbuf[ep0Dw + 3U], cbuf[ep0Dw + 4U]);
            cmm->release();
          }
          cm->release();
        }
      }
      if (logged == 0U) USB_LOG("post dcbaap all zero (slots 1..%u)\n", limit);
      mm->release();
    }
    dm->release();
  }
}

void runBareMetalControlProbe(MmIoWindow &hcd, MmIoWindow &bar2, const XhciSnapshot &snap) {
  uint32_t targetPort = 0U;
  uint32_t targetPsc = 0U;
  for (uint32_t i = 0U; i < snap.loggedPorts; ++i) {
    if (snap.portSc[i] & kXhciPortScCcs) {
      targetPort = i + 1U;
      targetPsc = snap.portSc[i];
      break;
    }
  }
  if (targetPort == 0U) {
    USB_LOG("selftest skipped: no connected port\n");
    return;
  }

  const IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
                            static_cast<IOOptionBits>(kIOMemoryMapperNone) |
                            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
  IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
      kernel_task, opts, 0x10000ULL, 0x000000FFFFFFC000ULL);
  if (!desc) {
    USB_LOG("selftest alloc failed\n");
    return;
  }
  if (desc->prepare(kIODirectionInOut) != kIOReturnSuccess) {
    desc->release();
    USB_LOG("selftest prepare failed\n");
    return;
  }
  auto *cpu = static_cast<uint8_t *>(desc->getBytesNoCopy());
  IOByteCount segLen = 0U;
  const uint64_t phys = static_cast<uint64_t>(
      desc->getPhysicalSegment(0U, &segLen, kIOMemoryMapperNone));
  if (!cpu || phys == 0ULL || segLen < 0x10000U) {
    desc->complete(kIODirectionInOut);
    desc->release();
    USB_LOG("selftest phys failed (seg=%llu)\n", static_cast<unsigned long long>(segLen));
    return;
  }
  memset(cpu, 0, 0x10000U);
  dmaCleanInv(cpu, 0x10000U);

  const uint32_t capLen = snap.cap.capLength;
  const uint32_t csz = snap.cap.csz;
  const uint32_t maxSlots = snap.cap.maxSlots;
  const uint32_t maxSp =
      (((snap.cap.hcsParams2 >> 21) & 0x1fU) << 5) | ((snap.cap.hcsParams2 >> 27) & 0x1fU);
  const uint32_t spCount = maxSp < 9U ? maxSp : 9U;
  uint32_t dbOff = 0U, rtsOff = 0U;
  MmIoWindow::read32Fn(&hcd, kXhciDbOff, &dbOff);
  MmIoWindow::read32Fn(&hcd, kXhciRtsOff, &rtsOff);
  dbOff &= ~0x3U;
  rtsOff &= ~0x1fU;
  auto *hcdBase = const_cast<uint8_t *>(hcd.base);

  // HCRST
  uint32_t cmd = 0U, sts = 0U;
  MmIoWindow::read32Fn(&hcd, capLen + kXhciOpUsbCmd, &cmd);
  MmIoWindow::write32Fn(&hcd, capLen + kXhciOpUsbCmd, cmd | 2U);
  for (uint32_t i = 0U; i < 200U; ++i) {
    IOSleep(1);
    MmIoWindow::read32Fn(&hcd, capLen + kXhciOpUsbCmd, &cmd);
    MmIoWindow::read32Fn(&hcd, capLen + kXhciOpUsbSts, &sts);
    if ((cmd & 2U) == 0U && (sts & kXhciStsCnr) == 0U) break;
  }
  const Status msgSt =
      mboxSend(bar2.io(), {kMboxCmdMsgEnabled, 0U}, 12500U, delayUsCallback, nullptr);

  // Buffer layout within 64 KiB contiguous DMA slab.
  const size_t kDcbaaOff = 0x0000U;
  const size_t kSpArrOff = 0x0400U;
  const size_t kErstOff = 0x0800U;
  const size_t kCmdOff = 0x1000U;
  const size_t kEvOff = 0x2000U;
  const size_t kInCtxOff = 0x3000U;
  const size_t kOutCtxOff = 0x4000U;
  const size_t kEp0Off = 0x5000U;
  const size_t kDataOff = 0x6000U;
  const size_t kSpPagesOff = 0x7000U;

  auto *dcbaa = reinterpret_cast<volatile uint64_t *>(cpu + kDcbaaOff);
  auto *spArr = reinterpret_cast<volatile uint64_t *>(cpu + kSpArrOff);
  for (uint32_t i = 0U; i < spCount; ++i) {
    spArr[i] = phys + kSpPagesOff + uint64_t(i) * 0x1000ULL;
  }
  if (spCount > 0U) dcbaa[0] = phys + kSpArrOff;
  auto *erst = reinterpret_cast<volatile uint32_t *>(cpu + kErstOff);
  erst[0] = uint32_t(phys + kEvOff);
  erst[1] = uint32_t((phys + kEvOff) >> 32);
  erst[2] = 64U;
  erst[3] = 0U;
  dmaCleanInv(cpu, 0x10000U);

  MmIoWindow::write32Fn(&hcd, capLen + kXhciOpConfig, maxSlots);
  splitWrite64(hcdBase, capLen + kXhciOpDcbaap, phys + kDcbaaOff);
  splitWrite64(hcdBase, capLen + kXhciOpCrcr, (phys + kCmdOff) | 1ULL);
  const uint32_t ir0 = rtsOff + kXhciRtsIr0Base;
  MmIoWindow::write32Fn(&hcd, ir0 + kXhciIrErstSz, 1U);
  splitWrite64(hcdBase, ir0 + kXhciIrErstBa, phys + kErstOff);
  splitWrite64(hcdBase, ir0 + kXhciIrErdp, (phys + kEvOff) | 8ULL);
  MmIoWindow::write32Fn(&hcd, ir0 + kXhciIrIman, 2U);
  MmIoWindow::write32Fn(&hcd, capLen + kXhciOpUsbCmd, 1U);
  for (uint32_t i = 0U; i < 100U; ++i) {
    IOSleep(1);
    MmIoWindow::read32Fn(&hcd, capLen + kXhciOpUsbSts, &sts);
    if ((sts & kXhciStsHch) == 0U) break;
  }

  // Single hardware root-port reset matching Linux xhci-hcd.
  const size_t pscOff = capLen + kXhciOpPortScBase + size_t(targetPort - 1U) * 0x10U;
  uint32_t psc = 0U;
  MmIoWindow::read32Fn(&hcd, pscOff, &psc);
  MmIoWindow::write32Fn(&hcd, pscOff, (psc & 0x0e00c200U) | 0x10U);
  for (uint32_t i = 0U; i < 100U; ++i) {
    IOSleep(1);
    MmIoWindow::read32Fn(&hcd, pscOff, &psc);
    if (psc & (1U << 21)) break;
  }
  MmIoWindow::write32Fn(&hcd, pscOff, (psc & 0x0e00c200U) | (1U << 21));
  IOSleep(50);
  MmIoWindow::read32Fn(&hcd, pscOff, &psc);
  const uint32_t speed = portSpeedCode(psc);
  USB_LOG("selftest port=%u initPsc=0x%08x postRstPsc=0x%08x sp=%u csz=%u maxSp=%u msg=%u sts=0x%x\n",
          targetPort, targetPsc, psc, speed, csz, maxSp, static_cast<unsigned>(msgSt), sts);

  uint32_t evIdx = 0U;
  auto pollEvent = [&](uint32_t timeoutMs, uint32_t outDw[4]) -> bool {
    for (uint32_t i = 0U; i < timeoutMs; ++i) {
      auto *ev = reinterpret_cast<volatile uint32_t *>(cpu + kEvOff + size_t(evIdx) * 16U);
      dmaCleanInv(cpu + kEvOff + size_t(evIdx) * 16U, 16U);
      if (ev[3] & 1U) {
        outDw[0] = ev[0];
        outDw[1] = ev[1];
        outDw[2] = ev[2];
        outDw[3] = ev[3];
        evIdx = (evIdx + 1U) & 63U;
        splitWrite64(hcdBase, ir0 + kXhciIrErdp, (phys + kEvOff + uint64_t(evIdx) * 16ULL) | 8ULL);
        return true;
      }
      IOSleep(1);
    }
    return false;
  };

  // ENABLE_SLOT
  auto *cmdRing = reinterpret_cast<volatile uint32_t *>(cpu + kCmdOff);
  cmdRing[0] = 0U;
  cmdRing[1] = 0U;
  cmdRing[2] = 0U;
  cmdRing[3] = (9U << 10) | 1U;
  dmaCleanInv(cpu + kCmdOff, 16U);
  MmIoWindow::write32Fn(&hcd, dbOff, 0U);
  uint32_t ev[4] = {};
  if (!pollEvent(100U, ev)) {
    USB_LOG("selftest ENABLE_SLOT timeout\n");
    goto cleanup;
  }
  {
    const uint32_t slotCc = (ev[2] >> 24) & 0xffU;
    const uint32_t slotId = (ev[3] >> 24) & 0xffU;
    USB_LOG("selftest ENABLE_SLOT cc=%u slot=%u\n", slotCc, slotId);
    if (slotCc != 1U || slotId == 0U || slotId > maxSlots) goto cleanup;

    // ADDRESS_DEVICE (BSR=0)
    const size_t stride = csz ? 64U : 32U;
    auto *icc = reinterpret_cast<volatile uint32_t *>(cpu + kInCtxOff);
    auto *slotCtx = reinterpret_cast<volatile uint32_t *>(cpu + kInCtxOff + stride);
    auto *ep0Ctx = reinterpret_cast<volatile uint32_t *>(cpu + kInCtxOff + 2U * stride);
    icc[1] = 0x3U;
    slotCtx[0] = (1U << 27) | (speed << 20);
    slotCtx[1] = (targetPort << 16);
    const uint32_t mps = (speed == 3U) ? 64U : ((speed == 4U || speed == 5U) ? 512U : 8U);
    ep0Ctx[1] = (mps << 16) | (4U << 3) | (3U << 1);
    const uint64_t trDeq = (phys + kEp0Off) | 1ULL;
    ep0Ctx[2] = uint32_t(trDeq);
    ep0Ctx[3] = uint32_t(trDeq >> 32);
    ep0Ctx[4] = 8U;
    dcbaa[slotId] = phys + kOutCtxOff;
    dmaCleanInv(cpu + kDcbaaOff, 512U);
    dmaCleanInv(cpu + kInCtxOff, 3U * stride);

    cmdRing[4] = uint32_t(phys + kInCtxOff);
    cmdRing[5] = uint32_t((phys + kInCtxOff) >> 32);
    cmdRing[6] = 0U;
    cmdRing[7] = (slotId << 24) | (11U << 10) | 1U;
    dmaCleanInv(cpu + kCmdOff + 16U, 16U);
    MmIoWindow::write32Fn(&hcd, dbOff, 0U);
    if (!pollEvent(100U, ev)) {
      USB_LOG("selftest ADDRESS_DEVICE timeout\n");
      goto cleanup;
    }
    dmaCleanInv(cpu + kOutCtxOff, 2U * stride);
    const auto *oslot = reinterpret_cast<const volatile uint32_t *>(cpu + kOutCtxOff);
    const auto *oep0 = reinterpret_cast<const volatile uint32_t *>(cpu + kOutCtxOff + stride);
    USB_LOG("selftest ADDRESS_DEVICE cc=%u slotCtx=[0x%08x 0x%08x 0x%08x 0x%08x] ep0Ctx=[0x%08x 0x%08x 0x%08x 0x%08x 0x%08x]\n",
            (ev[2] >> 24) & 0xffU,
            oslot[0], oslot[1], oslot[2], oslot[3],
            oep0[0], oep0[1], oep0[2], oep0[3], oep0[4]);
    if (((ev[2] >> 24) & 0xffU) != 1U) goto cleanup;

    IOSleep(20);

    // GET_DESCRIPTOR(DEVICE, 18) with IOC=1 on Setup, Data, and Status stages.
    auto *ep0 = reinterpret_cast<volatile uint32_t *>(cpu + kEp0Off);
    // TRB[0] Setup Stage (TRT=3 IN, Type=2, IDT=1, IOC=1, C=1)
    ep0[0] = 0x01000680U;
    ep0[1] = 0x00120000U;
    ep0[2] = 8U;
    ep0[3] = (3U << 16) | (2U << 10) | (1U << 6) | (1U << 5) | 1U;
    // TRB[1] Data Stage (DIR=1 IN, Type=3, IOC=1, ISP=1, C=1)
    ep0[4] = uint32_t(phys + kDataOff);
    ep0[5] = uint32_t((phys + kDataOff) >> 32);
    ep0[6] = 18U;
    ep0[7] = (1U << 16) | (3U << 10) | (1U << 5) | (1U << 2) | 1U;
    // TRB[2] Status Stage (DIR=0 OUT, Type=4, IOC=1, C=1)
    ep0[8] = 0U;
    ep0[9] = 0U;
    ep0[10] = 0U;
    ep0[11] = (4U << 10) | (1U << 5) | 1U;
    dmaCleanInv(cpu + kEp0Off, 64U);
    dmaCleanInv(cpu + kDataOff, 64U);
    MmIoWindow::write32Fn(&hcd, dbOff + size_t(slotId) * 4U, 1U);

    for (uint32_t k = 0U; k < 3U; ++k) {
      if (!pollEvent(100U, ev)) {
        USB_LOG("selftest GET_DESC ev[%u] timeout\n", k);
        break;
      }
      const uint64_t ptr = uint64_t(ev[0]) | (uint64_t(ev[1]) << 32);
      USB_LOG("selftest GET_DESC ev[%u] ptr=0x%llx(off=0x%llx) sts=0x%08x(cc=%u rem=%u) info=0x%08x\n",
              k, static_cast<unsigned long long>(ptr),
              static_cast<unsigned long long>(ptr - (phys + kEp0Off)),
              ev[2], (ev[2] >> 24) & 0xffU, ev[2] & 0xffffffU, ev[3]);
    }
    dmaCleanInv(cpu + kOutCtxOff, 2U * stride);
    dmaCleanInv(cpu + kDataOff, 64U);
    const uint16_t vid = static_cast<uint16_t>(
        uint32_t(cpu[kDataOff + 8]) | (uint32_t(cpu[kDataOff + 9]) << 8));
    const uint16_t pid = static_cast<uint16_t>(
        uint32_t(cpu[kDataOff + 10]) | (uint32_t(cpu[kDataOff + 11]) << 8));
    MmIoWindow::read32Fn(&hcd, pscOff, &psc);
    USB_LOG("selftest DONE psc=0x%08x ep0Ctx=[0x%08x 0x%08x 0x%08x 0x%08x 0x%08x] desc=%02x%02x%02x%02x vid=0x%04x pid=0x%04x\n",
            psc, oep0[0], oep0[1], oep0[2], oep0[3], oep0[4],
            cpu[kDataOff + 0], cpu[kDataOff + 1], cpu[kDataOff + 2], cpu[kDataOff + 3],
            vid, pid);
  }

cleanup:
  MmIoWindow::write32Fn(&hcd, capLen + kXhciOpUsbCmd, 0U);
  for (uint32_t i = 0U; i < 50U; ++i) {
    IOSleep(1);
    MmIoWindow::read32Fn(&hcd, capLen + kXhciOpUsbSts, &sts);
    if (sts & kXhciStsHch) break;
  }
  desc->complete(kIODirectionInOut);
  desc->release();
}

void mboxIsrBridge(void *ctx) {
  auto *mbox = static_cast<MboxContext *>(ctx);
  if (!mbox || !mbox->bar2.base) return;
  uint32_t smi = 0;
  if (MmIoWindow::read32Fn(&mbox->bar2, kBar2AruSmiIntr, &smi) != 0) return;
  if (smi == 0xffffffffU) {
    armcpu_spi_mask(kXusbMboxIntid, true);
    return;
  }
  if (smi != 0U) {
    MmIoWindow::write32Fn(&mbox->bar2, kBar2AruSmiIntr, smi);
  }
  if (smi & kMboxSmiIntrFwHang) {
    __atomic_fetch_add(&orin_usb_mbox_hang_count, 1U, __ATOMIC_RELAXED);
  }
  armcpu_spi_mask(kXusbMboxIntid, true);
  __atomic_store_n(&mbox->pending, 1U, __ATOMIC_RELEASE);
  thread_wakeup(const_cast<uint32_t *>(&mbox->waitEvent));
}

void mboxProcessPending(MboxContext *mbox) {
  MmioIo bar2 = mbox->bar2.io();
  uint32_t rawOut = 0;
  if (bar2.read32(bar2.cookie, kBar2AruMboxDataOut, &rawOut) != 0) return;
  const MboxMsg msg = mboxUnpack(rawOut);
  uint32_t cmdReg = 0;
  if (bar2.read32(bar2.cookie, kBar2AruMboxCmd, &cmdReg) == 0) {
    cmdReg &= ~kMboxDestSmi;
    bar2.write32(bar2.cookie, kBar2AruMboxCmd, cmdReg);
  }
  __atomic_fetch_add(&orin_usb_mbox_rx_count, 1U, __ATOMIC_RELAXED);

  const MboxAction act = handleMboxCommand(msg, mbox->falconClockKhz);
  if (act.clearOwnerImmediately) {
    bar2.write32(bar2.cookie, kBar2AruMboxOwner, kMboxOwnerNone);
  }
  if (act.unknownCmd) {
    USB_LOG("mbox unknown cmd=%u data=0x%x\n", msg.cmd, msg.data);
  }
  if (act.sendReply) {
    if (act.delay500UsBeforeAck) IOSleep(1);
    const Status st = mboxSend(bar2, act.reply, 12500U, delayUsCallback, nullptr);
    if (st == Status::Ok) {
      __atomic_fetch_add(&orin_usb_mbox_tx_count, 1U, __ATOMIC_RELAXED);
    } else {
      USB_LOG("mbox reply cmd=%u failed (%u)\n", act.reply.cmd, static_cast<unsigned>(st));
    }
  }
}

void mboxWorkerThread(void *ctx, wait_result_t) {
  auto *mbox = static_cast<MboxContext *>(ctx);
  while (__atomic_load_n(&mbox->stop, __ATOMIC_ACQUIRE) == 0U) {
    if (__atomic_exchange_n(&mbox->pending, 0U, __ATOMIC_ACQ_REL) != 0U) {
      mboxProcessPending(mbox);
      if (__atomic_load_n(&mbox->stop, __ATOMIC_ACQUIRE) == 0U &&
          __atomic_load_n(&mbox->spiAttached, __ATOMIC_ACQUIRE) != 0U) {
        armcpu_spi_mask(kXusbMboxIntid, false);
      }
      continue;
    }
    uint64_t deadline = 0;
    clock_interval_to_deadline(50U, kMillisecondScale, &deadline);
    assert_wait_timeout(const_cast<uint32_t *>(&mbox->waitEvent), THREAD_UNINT, 50U,
                        kMillisecondScale);
    if (__atomic_load_n(&mbox->pending, __ATOMIC_ACQUIRE) != 0U ||
        __atomic_load_n(&mbox->stop, __ATOMIC_ACQUIRE) != 0U) {
      clear_wait(current_thread(), THREAD_AWAKENED);
      continue;
    }
    thread_block(THREAD_CONTINUE_NULL);
    (void)deadline;
  }
  __atomic_store_n(&mbox->exited, 1U, __ATOMIC_RELEASE);
  thread_terminate(current_thread());
}

void stopMboxService() {
  __atomic_store_n(&gMbox.stop, 1U, __ATOMIC_RELEASE);
  if (__atomic_load_n(&gMbox.spiAttached, __ATOMIC_ACQUIRE) != 0U) {
    armcpu_spi_mask(kXusbMboxIntid, true);
  }
  thread_wakeup(const_cast<uint32_t *>(&gMbox.waitEvent));
  for (uint32_t i = 0; i < 200U && __atomic_load_n(&gMbox.exited, __ATOMIC_ACQUIRE) == 0U; ++i) {
    IOSleep(2);
  }
  gMbox.bar2.close();
}

void logSnapshot(const char *tag, const XhciSnapshot &xhci, bool xhciOk,
                 const PadctlSnapshot &pad, bool padOk, const SmmuStreamReport &smmu,
                 uint32_t cfg1, uint32_t cfg4, uint32_t cfg7, uint32_t axiCfg,
                 uint32_t mboxCmd, uint32_t mboxOwner, uint32_t smiIntr) {
  USB_LOG("%s smmu=0x%x idr0=0x%x scr0=0x%x gfsr=0x%x slot=%u matches=%u\n",
          tag, static_cast<unsigned>(smmu.action), smmu.idr0, smmu.scr0, smmu.gfsr,
          smmu.matchedSlot, smmu.matchCount);
  USB_LOG("%s fpci cfg1=0x%x cfg4=0x%x cfg7=0x%x axi=0x%x bar2 mbox_cmd=0x%x owner=%u smi=0x%x\n",
          tag, cfg1, cfg4, cfg7, axiCfg, mboxCmd, mboxOwner, smiIntr);
  if (padOk) {
    USB_LOG("%s padctl mux=0x%x u2cap=0x%x sscap=0x%x ss_cfg=0x%x elpg=0x%x/0x%x vbus_id=0x%x vbus_oc=0x%x u2_oc=0x%x oc_det=0x%x bias=0x%x/0x%x\n",
            tag, pad.usb2PadMux, pad.usb2PortCap, pad.ssPortCap, pad.ssPortCfg,
            pad.elpgProgram, pad.elpgProgram1, pad.vbusId, pad.vbusOcMap,
            pad.usb2OcMap, pad.ocDet, pad.biasCtl0, pad.biasCtl1);
    for (uint32_t i = 0; i < kPadctlPortCount; ++i) {
      USB_LOG("%s u2[%u] host=%u bat1=0x%x otg0=0x%x otg1=0x%x ao=0x%x/0x%x\n",
              tag, i, isUsb2PortHost(pad, i) ? 1U : 0U, pad.batChrgCtl1[i],
              pad.otgCtl0[i], pad.otgCtl1[i],
              pad.aoValid ? pad.aoSavedState[i] : 0U, pad.aoValid ? pad.aoPadCfg[i] : 0U);
    }
  }
  if (xhciOk) {
    USB_LOG("%s xhci ver=0x%04x caplen=0x%02x hcs1=0x%08x (ports=%u intrs=%u slots=%u) hcc1=0x%08x cmd=0x%x sts=0x%x pg=0x%x\n",
            tag, xhci.cap.hciVersion, xhci.cap.capLength, xhci.cap.hcsParams1,
            xhci.cap.maxPorts, xhci.cap.maxIntrs, xhci.cap.maxSlots,
            xhci.cap.hccParams1, xhci.usbCmd, xhci.usbSts, xhci.pageSize);
    for (uint32_t i = 0; i < xhci.loggedPorts; ++i) {
      const uint32_t psc = xhci.portSc[i];
      if (psc & (kXhciPortScCcs | kXhciPortScPed)) {
        const uint32_t sp = portSpeedCode(psc);
        USB_LOG("%s port[%u] sc=0x%08x ccs=%u ped=%u pp=%u speed=%s(%u)\n",
                tag, i + 1U, psc, psc & kXhciPortScCcs ? 1U : 0U,
                psc & kXhciPortScPed ? 1U : 0U, psc & kXhciPortScPp ? 1U : 0U,
                portSpeedName(sp), sp);
      }
    }
  } else {
    USB_LOG("%s xhci cap unreadable/powergated\n", tag);
  }
}

void logPostStartDiag(IOService *controller, bool verbose) {
  uint32_t childCount = 0;
  unsigned long pwrState = 0;
  unsigned long nubPwr = 0;
  uint8_t flag544 = 0;
  uint8_t capLen630 = 0;
  uint32_t maxPorts550 = 0;
  uint32_t hcs634 = 0;
  uint64_t ps2a8 = 0;
  uint32_t state2b0 = 0;
  uint64_t ports548 = 0;
  uint64_t devMem620 = 0;
  uint64_t caps650 = 0;
  uint64_t opBase658 = 0;
  uint32_t portMask = 0;
  uint32_t subOk = 0;
  uint32_t subMapOk = 0;
  uint32_t resFound = 0;
  uint32_t provOpen = 0;
  if (controller) {
    pwrState = controller->getPowerState();
    const auto *cb = reinterpret_cast<const volatile uint8_t *>(controller);
    ps2a8 = *reinterpret_cast<const volatile uint64_t *>(cb + 0x2a8);
    state2b0 = *reinterpret_cast<const volatile uint32_t *>(cb + 0x2b0);
    flag544 = cb[0x544];
    ports548 = *reinterpret_cast<const volatile uint64_t *>(cb + 0x548);
    maxPorts550 = *reinterpret_cast<const volatile uint32_t *>(cb + 0x550);
    devMem620 = *reinterpret_cast<const volatile uint64_t *>(cb + 0x620);
    capLen630 = cb[0x630];
    hcs634 = *reinterpret_cast<const volatile uint32_t *>(cb + 0x634);
    caps650 = *reinterpret_cast<const volatile uint64_t *>(cb + 0x650);
    opBase658 = *reinterpret_cast<const volatile uint64_t *>(cb + 0x658);
    if (ports548 != 0ULL && maxPorts550 <= 32U) {
      const auto *arr = reinterpret_cast<const volatile uint64_t *>(ports548);
      for (uint32_t i = 0; i < maxPorts550; ++i) {
        if (arr[i] != 0ULL) portMask |= (1U << i);
      }
    }
    if (OSIterator *it = controller->getChildIterator(gIOServicePlane)) {
      while (OSObject *obj = it->getNextObject()) {
        (void)obj;
        ++childCount;
      }
      it->release();
    }
    if (IOService *prov = controller->getProvider()) {
      nubPwr = prov->getPowerState();
      provOpen = prov->isOpen(controller) ? 1U : 0U;
      if (verbose) {
        if (IODeviceMemory *m0 = prov->getDeviceMemoryWithIndex(0)) {
          if (IODeviceMemory *sub = IODeviceMemory::withSubRange(m0, 0x420U, 0x10U)) {
            subOk = 1U;
            if (IOMemoryMap *sm = sub->map(0)) {
              subMapOk = (sm->getVirtualAddress() != 0U) ? 1U : 0U;
              sm->release();
            }
            sub->release();
          }
        }
      }
    }
    if (verbose) {
      if (OSDictionary *match = IOService::serviceMatching("AppleUSBHostResources")) {
        if (IOService *res = IOService::waitForMatchingService(match, 0ULL)) {
          resFound = 1U;
          res->release();
        }
        match->release();
      }
    }
  }

  const unsigned pmTreeOn = (&armdt_platform_pm_tree && armdt_platform_pm_tree != 0U) ? 1U : 0U;
  USB_LOG("post ctrl pwr=%lu/%lu open=%u children=%u f544=%u mp550=%u hcs634=0x%08x irq=%u pm_tree=%u sec=(polls=%u prog=%u drains=%u ip=%u skip=%u db=%u/%u) mrx=%u mtx=%u hang=%u\n",
          pwrState, nubPwr, provOpen, childCount, unsigned(flag544), maxPorts550, hcs634,
          orin_usb_xhci_irq_count, pmTreeOn,
          orin_usb_sec_polls, orin_usb_sec_progress, orin_usb_sec_drains, orin_usb_sec_ip_clears,
          orin_usb_sec_skips,
          orin_usb_db_cmd, orin_usb_db_ep,
          orin_usb_mbox_rx_count, orin_usb_mbox_tx_count, orin_usb_mbox_hang_count);
  if (!verbose) return;

  MmIoWindow hcd, fpci;
  const bool hcdOk = hcd.open(kXusbHcdBase, kXusbHcdSize);
  const bool fpciOk = fpci.open(kXusbFpciBase, kXusbFpciSize);

  uint32_t cfg1 = 0, cfg4 = 0, cfg7 = 0, axiCfg = 0;
  if (fpciOk) {
    MmIoWindow::read32Fn(&fpci, kFpciCfg1, &cfg1);
    MmIoWindow::read32Fn(&fpci, kFpciCfg4, &cfg4);
    MmIoWindow::read32Fn(&fpci, kFpciCfg7, &cfg7);
    MmIoWindow::read32Fn(&fpci, kFpciCfgAxiCfg, &axiCfg);
    fpci.close();
  }

  uint32_t mboxCmd = 0, mboxOwner = 0, smiIntr = 0, falcCtl = 0;
  if (gMbox.bar2.base) {
    MmIoWindow::read32Fn(&gMbox.bar2, kBar2AruMboxCmd, &mboxCmd);
    MmIoWindow::read32Fn(&gMbox.bar2, kBar2AruMboxOwner, &mboxOwner);
    MmIoWindow::read32Fn(&gMbox.bar2, kBar2AruSmiIntr, &smiIntr);
    bar2CsbRead32(gMbox.bar2.io(), kCsbFalcCpuCtl, &falcCtl);
  }

  USB_LOG("post fpci cfg1=0x%x cfg4=0x%x cfg7=0x%x axi=0x%x bar2 cmd=0x%x own=%u smi=0x%x cpuctl=0x%x\n",
          cfg1, cfg4, cfg7, axiCfg, mboxCmd, mboxOwner, smiIntr, falcCtl);
  USB_LOG("post priv s2a8=%llu s2b0=%u p548=0x%llx pmask=0x%x dm620=0x%llx cl=0x%x cap650=0x%llx op658=0x%llx sub=%u/%u res=%u\n",
          static_cast<unsigned long long>(ps2a8), state2b0,
          static_cast<unsigned long long>(ports548), portMask,
          static_cast<unsigned long long>(devMem620), unsigned(capLen630),
          static_cast<unsigned long long>(caps650),
          static_cast<unsigned long long>(opBase658),
          subOk, subMapOk, resFound);

  if (!hcdOk) {
    USB_LOG("post hcd map failed\n");
    return;
  }

  uint32_t capBase = 0, hcs1 = 0, hcc1 = 0, dbOff = 0, rtsOff = 0;
  MmIoWindow::read32Fn(&hcd, kXhciCapLength, &capBase);
  MmIoWindow::read32Fn(&hcd, kXhciHcsParams1, &hcs1);
  MmIoWindow::read32Fn(&hcd, kXhciHccParams1, &hcc1);
  MmIoWindow::read32Fn(&hcd, kXhciDbOff, &dbOff);
  MmIoWindow::read32Fn(&hcd, kXhciRtsOff, &rtsOff);
  const size_t capLen = capBase & 0xffU;
  const uint32_t maxPorts = (hcs1 >> 24) & 0xffU;

  if (capLen >= 0x20U && capLen + 0x40U <= hcd.bytes) {
    uint32_t cmd = 0, sts = 0, pg = 0, dn = 0, cfg = 0;
    MmIoWindow::read32Fn(&hcd, capLen + kXhciOpUsbCmd, &cmd);
    MmIoWindow::read32Fn(&hcd, capLen + kXhciOpUsbSts, &sts);
    MmIoWindow::read32Fn(&hcd, capLen + kXhciOpPageSize, &pg);
    MmIoWindow::read32Fn(&hcd, capLen + kXhciOpDnCtrl, &dn);
    MmIoWindow::read32Fn(&hcd, capLen + kXhciOpConfig, &cfg);
    const void *hcdBase = const_cast<uint8_t *>(hcd.base);
    const uint64_t crcr = splitRead64(hcdBase, uint32_t(capLen + kXhciOpCrcr));
    const uint64_t dcbaap = splitRead64(hcdBase, uint32_t(capLen + kXhciOpDcbaap));
    USB_LOG("post op cmd=0x%x sts=0x%x pg=0x%x dn=0x%x cfg=0x%x crcr=0x%llx dcbaap=0x%llx\n",
            cmd, sts, pg, dn, cfg,
            static_cast<unsigned long long>(crcr),
            static_cast<unsigned long long>(dcbaap));

    const uint32_t limit = maxPorts < kXhciMaxLogPorts ? maxPorts : kXhciMaxLogPorts;
    for (uint32_t i = 0; i < limit; ++i) {
      const size_t off = capLen + kXhciOpPortScBase + size_t(i) * 0x10U;
      if (off + 4U > hcd.bytes) break;
      uint32_t psc = 0;
      MmIoWindow::read32Fn(&hcd, off, &psc);
      const uint32_t sp = portSpeedCode(psc);
      USB_LOG("post port[%u] sc=0x%08x ccs=%u ped=%u pp=%u sp=%s(%u)\n",
              i + 1U, psc, psc & kXhciPortScCcs ? 1U : 0U,
              psc & kXhciPortScPed ? 1U : 0U, psc & kXhciPortScPp ? 1U : 0U,
              portSpeedName(sp), sp);
    }
    dumpDcbaaContexts(dcbaap, hcs1 & 0xffU, (hcc1 >> 2) & 1U);
  }

  const size_t rts = rtsOff & ~0x1fU;
  if (rts != 0U && rts + kXhciRtsIr0Base + 0x20U <= hcd.bytes) {
    uint32_t mfi = 0, iman = 0, imod = 0, erstsz = 0;
    MmIoWindow::read32Fn(&hcd, rts + kXhciRtsMfIndex, &mfi);
    MmIoWindow::read32Fn(&hcd, rts + kXhciRtsIr0Base + kXhciIrIman, &iman);
    MmIoWindow::read32Fn(&hcd, rts + kXhciRtsIr0Base + kXhciIrImod, &imod);
    MmIoWindow::read32Fn(&hcd, rts + kXhciRtsIr0Base + kXhciIrErstSz, &erstsz);
    const void *hcdBase = const_cast<uint8_t *>(hcd.base);
    const uint64_t erstba = splitRead64(hcdBase, uint32_t(rts + kXhciRtsIr0Base + kXhciIrErstBa));
    const uint64_t erdp = splitRead64(hcdBase, uint32_t(rts + kXhciRtsIr0Base + kXhciIrErdp));
    USB_LOG("post ir0 mfi=0x%x iman=0x%x imod=0x%x erstsz=%u erstba=0x%llx erdp=0x%llx dboff=0x%x rts=0x%x\n",
            mfi, iman, imod, erstsz,
            static_cast<unsigned long long>(erstba),
            static_cast<unsigned long long>(erdp), dbOff, rtsOff);
    dumpInterrupterEvents("ir0", erstba, 8U);
  }
  if (rts != 0U && rts + kXhciRtsIr0Base + 0x40U <= hcd.bytes) {
    const size_t ir1Off = rts + kXhciRtsIr0Base + 0x20U;
    uint32_t iman1 = 0, imod1 = 0, erstsz1 = 0;
    MmIoWindow::read32Fn(&hcd, ir1Off + kXhciIrIman, &iman1);
    MmIoWindow::read32Fn(&hcd, ir1Off + kXhciIrImod, &imod1);
    MmIoWindow::read32Fn(&hcd, ir1Off + kXhciIrErstSz, &erstsz1);
    const void *hcdBase = const_cast<uint8_t *>(hcd.base);
    const uint64_t erstba1 = splitRead64(hcdBase, uint32_t(ir1Off + kXhciIrErstBa));
    const uint64_t erdp1 = splitRead64(hcdBase, uint32_t(ir1Off + kXhciIrErdp));
    USB_LOG("post ir1 iman=0x%x imod=0x%x erstsz=%u erstba=0x%llx erdp=0x%llx\n",
            iman1, imod1, erstsz1,
            static_cast<unsigned long long>(erstba1),
            static_cast<unsigned long long>(erdp1));
    dumpInterrupterEvents("ir1", erstba1, 12U);
  }

  size_t ecp = size_t((hcc1 >> 16) & 0xffffU) * 4U;
  for (uint32_t idx = 0; idx < 12U && ecp != 0U && ecp + 16U <= hcd.bytes; ++idx) {
    uint32_t d0 = 0, d1 = 0, d2 = 0, d3 = 0;
    MmIoWindow::read32Fn(&hcd, ecp + 0U, &d0);
    MmIoWindow::read32Fn(&hcd, ecp + 4U, &d1);
    MmIoWindow::read32Fn(&hcd, ecp + 8U, &d2);
    MmIoWindow::read32Fn(&hcd, ecp + 12U, &d3);
    const uint32_t capId = d0 & 0xffU;
    const uint32_t next = ((d0 >> 8) & 0xffU) * 4U;
    if (next >= 24U && ecp + 24U <= hcd.bytes) {
      uint32_t d4 = 0, d5 = 0;
      MmIoWindow::read32Fn(&hcd, ecp + 16U, &d4);
      MmIoWindow::read32Fn(&hcd, ecp + 20U, &d5);
      USB_LOG("post xecp[%u]@0x%zx id=%u next=%u d0=0x%08x d1=0x%08x d2=0x%08x d3=0x%08x d4=0x%08x d5=0x%08x\n",
              idx, ecp, capId, next, d0, d1, d2, d3, d4, d5);
    } else {
      USB_LOG("post xecp[%u]@0x%zx id=%u next=%u d0=0x%08x d1=0x%08x d2=0x%08x d3=0x%08x\n",
              idx, ecp, capId, next, d0, d1, d2, d3);
    }
    if (next == 0U || ecp + next > hcd.bytes) break;
    ecp += next;
  }

  hcd.close();
}

} // namespace

// Synthetic provider nub exposing HCD MMIO (0x03610000, 256 KiB) and GICv3 INTID 195.
class OrinUsbXhciNub : public IOService {
  OSDeclareDefaultStructors(OrinUsbXhciNub)

  IODeviceMemory *fHcdMem = nullptr;
  OSObject *fIrqTarget = nullptr;
  IOInterruptAction fIrqHandler = nullptr;
  void *fIrqRefCon = nullptr;
  volatile uint32_t fIrqAttached = 0;
  volatile uint32_t fIrqEnabled = 0;

  static void isrBridge(void *ctx) {
    auto *self = static_cast<OrinUsbXhciNub *>(ctx);
    if (!self) return;
    if (__atomic_load_n(&self->fIrqEnabled, __ATOMIC_ACQUIRE) == 0U) {
      armcpu_spi_mask(kXusbXhciIntid, true);
      return;
    }
    const IOInterruptAction handler = __atomic_load_n(&self->fIrqHandler, __ATOMIC_ACQUIRE);
    if (!handler) {
      armcpu_spi_mask(kXusbXhciIntid, true);
      return;
    }
    __atomic_fetch_add(&orin_usb_xhci_irq_count, 1U, __ATOMIC_RELAXED);
    handler(self->fIrqTarget, self->fIrqRefCon, self, 0);
  }

public:
  bool initWithHardware() {
    if (!IOService::init(nullptr)) return false;
    setName("usb");
    setLocation("3610000");
    setProperty("compatible", "nvidia,tegra234-xusb");
    setProperty("device_type", "usb");
    setProperty("built-in", kOSBooleanTrue);
    setProperty("locationID", static_cast<unsigned long long>(kXusbHcdBase), 32);
    setProperty("kUSBWakeExtraCurrentLimit", 1000ULL, 32);
    fHcdMem = IODeviceMemory::withRange(kXusbHcdBase, kXusbHcdSize);
    if (!fHcdMem) return false;
    OSObject *objs[1] = {fHcdMem};
    OSArray *memArr = OSArray::withObjects(const_cast<const OSObject **>(objs), 1);
    if (!memArr) return false;
    setDeviceMemory(memArr);
    memArr->release();
    return true;
  }

  void free() override {
    if (__atomic_load_n(&fIrqAttached, __ATOMIC_ACQUIRE) != 0U) {
      __atomic_store_n(&fIrqEnabled, 0U, __ATOMIC_RELEASE);
      armcpu_spi_mask(kXusbXhciIntid, true);
      __atomic_store_n(&fIrqHandler, nullptr, __ATOMIC_RELEASE);
    }
    OSSafeReleaseNULL(fHcdMem);
    IOService::free();
  }

  IOReturn getInterruptType(int source, int *interruptType) override {
    if (source != 0) return kIOReturnNoInterrupt;
    if (!interruptType) return kIOReturnBadArgument;
    *interruptType = kIOInterruptTypeLevel;
    return kIOReturnSuccess;
  }

  using IOService::registerInterrupt;

  IOReturn registerInterrupt(int source, OSObject *target,
                             IOInterruptAction handler, void *refCon = nullptr) override {
    if (source != 0) return kIOReturnNoInterrupt;
    if (!target || !handler) return kIOReturnBadArgument;
    fIrqTarget = target;
    fIrqRefCon = refCon;
    __atomic_store_n(&fIrqEnabled, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&fIrqHandler, handler, __ATOMIC_RELEASE);
    if (__atomic_load_n(&fIrqAttached, __ATOMIC_ACQUIRE) == 0U) {
      uint32_t rb = 0;
      uint64_t rt = 0;
      const IOReturn ir = armcpu_spi_attach(kXusbXhciIntid, false, isrBridge, this, &rb, &rt);
      if (ir != kIOReturnSuccess) {
        __atomic_store_n(&fIrqHandler, nullptr, __ATOMIC_RELEASE);
        fIrqTarget = nullptr;
        fIrqRefCon = nullptr;
        USB_LOG("armcpu_spi_attach(%u) failed (0x%x)\n", kXusbXhciIntid, static_cast<unsigned>(ir));
        return ir;
      }
      armcpu_spi_mask(kXusbXhciIntid, true);
      __atomic_store_n(&fIrqAttached, 1U, __ATOMIC_RELEASE);
      USB_LOG("xhci irq INTID %u attached rb=0x%x rt=0x%llx\n",
              kXusbXhciIntid, rb, static_cast<unsigned long long>(rt));
    }
    return kIOReturnSuccess;
  }

  IOReturn unregisterInterrupt(int source) override {
    if (source != 0) return kIOReturnNoInterrupt;
    __atomic_store_n(&fIrqEnabled, 0U, __ATOMIC_RELEASE);
    if (__atomic_load_n(&fIrqAttached, __ATOMIC_ACQUIRE) != 0U) {
      armcpu_spi_mask(kXusbXhciIntid, true);
    }
    fullBarrier();
    __atomic_store_n(&fIrqHandler, nullptr, __ATOMIC_RELEASE);
    fIrqTarget = nullptr;
    fIrqRefCon = nullptr;
    return kIOReturnSuccess;
  }

  IOReturn enableInterrupt(int source) override {
    if (source != 0) return kIOReturnNoInterrupt;
    if (__atomic_load_n(&fIrqAttached, __ATOMIC_ACQUIRE) == 0U) return kIOReturnNotReady;
    __atomic_store_n(&fIrqEnabled, 1U, __ATOMIC_RELEASE);
    return armcpu_spi_mask(kXusbXhciIntid, false);
  }

  IOReturn disableInterrupt(int source) override {
    if (source != 0) return kIOReturnNoInterrupt;
    __atomic_store_n(&fIrqEnabled, 0U, __ATOMIC_RELEASE);
    if (__atomic_load_n(&fIrqAttached, __ATOMIC_ACQUIRE) == 0U) return kIOReturnSuccess;
    return armcpu_spi_mask(kXusbXhciIntid, true);
  }
};

OSDefineMetaClassAndStructors(OrinUsbXhciNub, IOService)

// Native AppleUSBXHCI subclass for Tegra234 XUSB.
class OrinUsbXhci : public AppleUSBXHCI {
  OSDeclareDefaultStructors(OrinUsbXhci)

  uint32_t fRaise2FailCount = 0;
  bool fRaise3OkLogged = false;
  IOMemoryMap *fHcdMap = nullptr;
  volatile uint32_t *fHcdBase = nullptr;
  IOTimerEventSource *fSecondaryTimer = nullptr;
  IOFilterInterruptEventSource *fSecondaryIsoSource = nullptr;
  volatile uint32_t fSecAttached = 0;
  volatile uint64_t fLastDbAbs = 0;
  uint64_t fLastActivityAbs = 0;
  uint64_t fIdleWindowAbs = 0;
  uint32_t fLastPolledDbCount = 0;
  uint32_t fSecRtsOff = 0;    // cached RTSOFF (capability, constant after start)
  uint32_t fSecMaxIntrs = 0;  // cached HCSPARAMS1.MaxIntrs

  static bool secondaryIsoFilter(OSObject *owner, IOFilterInterruptEventSource *) {
    auto *host = static_cast<OrinUsbXhci *>(owner);
    if (!host || host->isInactive() || !host->fHcdBase ||
        host->getPowerState() != kUsbHostPowerStateOn) {
      return false;
    }
    return false;
  }

  static void secondaryIsoAction(OSObject *owner, IOInterruptEventSource *source, int count) {
    auto *host = static_cast<OrinUsbXhci *>(owner);
    if (!host || host->isInactive() || !host->fHcdBase ||
        host->getPowerState() != kUsbHostPowerStateOn) {
      return;
    }
    host->AppleUSBXHCI::isochronousInterrupt(source, count);
  }

  static void secondaryTimerAction(OSObject *owner, IOTimerEventSource *timer) {
    auto *host = static_cast<OrinUsbXhci *>(owner);
    if (!host || host->isInactive() ||
        __atomic_load_n(&host->fSecAttached, __ATOMIC_ACQUIRE) == 0U) {
      return;
    }
    bool progress = false;
    if (host->fHcdBase && host->getPowerState() == kUsbHostPowerStateOn) {
      progress = host->serviceSecondaryInterrupts();
    }
    if (!host->isInactive() &&
        __atomic_load_n(&host->fSecAttached, __ATOMIC_ACQUIRE) != 0U && timer) {
      const uint64_t now = mach_absolute_time();
      if (progress) host->fLastActivityAbs = now;
      const uint64_t dbAbs = __atomic_load_n(&host->fLastDbAbs, __ATOMIC_ACQUIRE);
      const uint64_t latest = dbAbs > host->fLastActivityAbs ? dbAbs : host->fLastActivityAbs;
      const bool fast = (latest != 0ULL && now >= latest && (now - latest) < host->fIdleWindowAbs);
      if (fast) {
        timer->setTimeoutUS(kXhciSecActivePollUs);
      } else {
        timer->setTimeoutUS(kXhciSecIdlePollUs);
      }
    }
  }

  bool serviceSecondaryInterrupts() {
    volatile uint32_t *regs = fHcdBase;
    if (isInactive() || !regs || getPowerState() != kUsbHostPowerStateOn) {
      return false;
    }
    const uint32_t pollIdx = __atomic_fetch_add(&orin_usb_sec_polls, 1U, __ATOMIC_RELAXED);
    // RTSOFF/MaxIntrs are read-only capability registers: read the uncached
    // MMIO once instead of on every 0.5-2 ms poll (saves 2 of ~10 reads/poll).
    if (fSecRtsOff == 0U) {
      const uint32_t rts = regs[kXhciRtsOff / 4] & ~31U;
      const uint32_t mi = (regs[kXhciHcsParams1 / 4] >> 8) & 0x7ffU;
      if (rts < 0x20U || rts > kXusbHcdSize - 0x80U || mi < 2U) {
        return false;
      }
      fSecMaxIntrs = mi;
      fSecRtsOff = rts;
    }
    const uint32_t rtsOff = fSecRtsOff;
    const uint32_t maxIntrs = fSecMaxIntrs;
    volatile uint32_t *ir1 = regs + (rtsOff + 0x40U) / 4;
    volatile uint32_t *ir2 = regs + (rtsOff + 0x60U) / 4;
    const bool normalReady = (ir1[2] & 0xffffU) != 0U;
    const bool isoReady = (maxIntrs > 2U) && ((ir2[2] & 0xffffU) != 0U);
    const uint64_t isoBefore =
        isoReady ? splitRead64(const_cast<const uint32_t *>(ir2), kXhciIrErdp) : 0ULL;

    const uint32_t dbCount = __atomic_load_n(&orin_usb_db_cmd, __ATOMIC_RELAXED) +
                             __atomic_load_n(&orin_usb_db_ep, __ATOMIC_RELAXED);
    const bool dbChanged = (dbCount != fLastPolledDbCount);
    if (dbChanged) {
      fLastPolledDbCount = dbCount;
    }
    const bool safetyCheck = dbChanged || ((pollIdx & kXhciSecSafetyCheckMask) == 0U);

    // Tegra234 routes one host SPI (INTID 195) to interrupter 0. Service
    // interrupters 1 (normal) and 2 (isochronous) on the xHCI work loop,
    // skipping idle handler calls when both IMAN.IP and ERDP.EHB are clear
    // (with a periodic + post-doorbell safety check), clearing RW1C IMAN.IP
    // before draining, and stopping immediately when ERDP does not advance.
    bool isoRan = false;
    if (isoReady && fSecondaryIsoSource) {
      const uint32_t ir2Iman = ir2[kXhciIrIman / 4U];
      if (secondaryInterrupterHasPending(ir2Iman, isoBefore)) {
        if ((ir2Iman & kXhciImanIp) != 0U) {
          ir2[kXhciIrIman / 4U] = ir2Iman;
          fullBarrier();
          __atomic_fetch_add(&orin_usb_sec_ip_clears, 1U, __ATOMIC_RELAXED);
        }
        AppleUSBXHCI::isochronousInterrupt(fSecondaryIsoSource, 0);
        isoRan = true;
      }
    }
    bool normalProgressed = false;
    if (normalReady) {
      const SecondaryDrainResult res = drainSecondaryInterrupter(
          kXhciSecMaxPasses,
          [ir1]() -> uint32_t { return ir1[kXhciIrIman / 4U]; },
          [ir1](uint32_t v) {
            ir1[kXhciIrIman / 4U] = v;
            fullBarrier();
          },
          [ir1]() -> uint64_t {
            return splitRead64(const_cast<const uint32_t *>(ir1), kXhciIrErdp);
          },
          [this]() { AppleUSBXHCI::ioInterrupt(nullptr, 0); },
          safetyCheck);
      if (res.skipped) {
        __atomic_fetch_add(&orin_usb_sec_skips, 1U, __ATOMIC_RELAXED);
      }
      if (res.drains != 0U) {
        __atomic_fetch_add(&orin_usb_sec_drains, res.drains, __ATOMIC_RELAXED);
      }
      if (res.ipClears != 0U) {
        __atomic_fetch_add(&orin_usb_sec_ip_clears, res.ipClears, __ATOMIC_RELAXED);
      }
      normalProgressed = res.progressed;
    }
    const uint64_t isoAfter =
        isoRan ? splitRead64(const_cast<const uint32_t *>(ir2), kXhciIrErdp) : isoBefore;
    const bool progressed =
        normalProgressed || (((isoBefore ^ isoAfter) & kXhciErdpAddrMask) != 0ULL);
    if (progressed) {
      __atomic_fetch_add(&orin_usb_sec_progress, 1U, __ATOMIC_RELAXED);
    }
    return progressed;
  }

public:
  bool start(IOService *provider) override {
    if (!provider || provider->getDeviceMemoryCount() == 0U) {
      USB_LOG("start refused: missing provider HCD memory\n");
      return false;
    }
    IODeviceMemory *hcdMem = provider->getDeviceMemoryWithIndex(0);
    fHcdMap = hcdMem ? hcdMem->map(kIOMapInhibitCache) : nullptr;
    fHcdBase = fHcdMap ? reinterpret_cast<volatile uint32_t *>(fHcdMap->getVirtualAddress()) : nullptr;
    if (!fHcdMap || !fHcdBase) {
      fHcdBase = nullptr;
      OSSafeReleaseNULL(fHcdMap);
      USB_LOG("start refused: failed to map provider HCD memory\n");
      return false;
    }
    // Generic ARM64 XNU builds lack HAS_UCNORMAL_MEM, so AppleUSBHostController::init()
    // leaves fInternalBufferOptions (0x5ac) and IO buffer options (0x5b0) write-back
    // cacheable. Because smmu_niso1 runs in CLIENTPD=1 bypass without CCPLEX snooping,
    // force Normal Non-Cacheable (kIOMapWriteCombineCache = 0x400; never Device 0x100/0x700)
    // for all rings, contexts, and transfer buffers before AppleUSBXHCI::start().
    static_assert(kIOMapWriteCombineCache == 0x400U, "expected kIOMapWriteCombineCache=0x400");
    auto *cb = reinterpret_cast<uint8_t *>(this);
    uint32_t &internalOpts = *reinterpret_cast<uint32_t *>(cb + 0x5ac);
    uint32_t &ioBufOpts = *reinterpret_cast<uint32_t *>(cb + 0x5b0);
    internalOpts = (internalOpts & ~uint32_t(kIOMapCacheMask)) | kIOMapWriteCombineCache;
    ioBufOpts = (ioBufOpts & ~uint32_t(kIOMapCacheMask)) | kIOMapWriteCombineCache;
    USB_LOG("DMA buffer options set non-cacheable (0x5ac=0x%x 0x5b0=0x%x)\n",
            internalOpts, ioBufOpts);
    USB_LOG("AppleUSBXHCI::start on usb@3610000\n");
    const bool ok = AppleUSBXHCI::start(provider);
    USB_LOG("AppleUSBXHCI::start -> %s\n", ok ? "OK" : "FAIL");
    if (!ok) {
      fHcdBase = nullptr;
      OSSafeReleaseNULL(fHcdMap);
      return false;
    }
    nanoseconds_to_absolutetime(20000000ULL, &fIdleWindowAbs);
    fLastActivityAbs = mach_absolute_time();
    IOWorkLoop *loop = getWorkLoop();
    fSecondaryIsoSource = IOFilterInterruptEventSource::filterInterruptEventSource(
        this, secondaryIsoAction, secondaryIsoFilter, nullptr, 2);
    fSecondaryTimer = IOTimerEventSource::timerEventSource(this, secondaryTimerAction);
    if (!loop || !fSecondaryIsoSource || !fSecondaryTimer ||
        loop->addEventSource(fSecondaryIsoSource) != kIOReturnSuccess ||
        loop->addEventSource(fSecondaryTimer) != kIOReturnSuccess) {
      if (fSecondaryTimer && fSecondaryTimer->getWorkLoop()) {
        fSecondaryTimer->getWorkLoop()->removeEventSource(fSecondaryTimer);
      }
      if (fSecondaryIsoSource && fSecondaryIsoSource->getWorkLoop()) {
        fSecondaryIsoSource->getWorkLoop()->removeEventSource(fSecondaryIsoSource);
      }
      OSSafeReleaseNULL(fSecondaryTimer);
      OSSafeReleaseNULL(fSecondaryIsoSource);
      __atomic_store_n(&fSecAttached, 0U, __ATOMIC_RELEASE);
      USB_LOG("start failed: secondary interrupter workloop setup\n");
      AppleUSBXHCI::stop(provider);
      fHcdBase = nullptr;
      OSSafeReleaseNULL(fHcdMap);
      return false;
    }
    __atomic_store_n(&fSecAttached, 1U, __ATOMIC_RELEASE);
    fSecondaryTimer->setTimeoutUS(kXhciSecIdlePollUs);
    USB_LOG("secondary interrupters (IR1/IR2) attached (active=%uus idle=%uus)\n",
            kXhciSecActivePollUs, kXhciSecIdlePollUs);
    return true;
  }

  void stop(IOService *provider) override {
    __atomic_store_n(&fSecAttached, 0U, __ATOMIC_RELEASE);
    if (fSecondaryTimer) {
      fSecondaryTimer->disable();
      fSecondaryTimer->cancelTimeout();
      if (IOWorkLoop *loop = fSecondaryTimer->getWorkLoop()) {
        loop->removeEventSource(fSecondaryTimer);
      }
      OSSafeReleaseNULL(fSecondaryTimer);
    }
    if (fSecondaryIsoSource) {
      fSecondaryIsoSource->disable();
      if (IOWorkLoop *loop = fSecondaryIsoSource->getWorkLoop()) {
        loop->removeEventSource(fSecondaryIsoSource);
      }
      OSSafeReleaseNULL(fSecondaryIsoSource);
    }
    USB_LOG("AppleUSBXHCI::stop\n");
    AppleUSBXHCI::stop(provider);
    fHcdBase = nullptr;
    OSSafeReleaseNULL(fHcdMap);
  }

  IOReturn ringDoorbell(uint32_t slot, uint32_t target) override {
    __asm__ volatile("dmb oshst" ::: "memory");
    const IOReturn rc = AppleUSBXHCI::ringDoorbell(slot, target);
    if (rc == kIOReturnSuccess) {
      if (fHcdBase) {
        const uint32_t dbOff = fHcdBase[kXhciDbOff / 4] & ~3U;
        const uint32_t maxSlots = fHcdBase[kXhciHcsParams1 / 4] & 0xffU;
        if (slot <= maxSlots && dbOff >= 0x20U && dbOff <= kXusbHcdSize - 4U - slot * 4U) {
          (void)fHcdBase[dbOff / 4 + slot];
        }
      }
      __atomic_store_n(&fLastDbAbs, mach_absolute_time(), __ATOMIC_RELEASE);
      if (slot == 0U) {
        __atomic_fetch_add(&orin_usb_db_cmd, 1U, __ATOMIC_RELAXED);
      } else {
        __atomic_fetch_add(&orin_usb_db_ep, 1U, __ATOMIC_RELAXED);
      }
    }
    return rc;
  }

  uint32_t XHCI_DESIRED_POWER() override {
    return kUsbHostPowerStateOn;
  }

  IOReturn XHCI_RAISE_POWER(unsigned long newState) override {
    const IOReturn rc = AppleUSBXHCI::XHCI_RAISE_POWER(newState);
    const auto *cb = reinterpret_cast<const volatile uint8_t *>(this);
    const uint64_t s2a8 = *reinterpret_cast<const volatile uint64_t *>(cb + 0x2a8);
    const uint32_t s2b0 = *reinterpret_cast<const volatile uint32_t *>(cb + 0x2b0);
    if (newState == 2UL && rc != kIOReturnSuccess) {
      const uint32_t n = ++fRaise2FailCount;
      if (n <= 3U || (n % 10U) == 0U) {
        const auto *op = *reinterpret_cast<const volatile uint8_t *const volatile *>(cb + 0x658);
        // cb + 0x650 points to xecp (+0x600), not capBase; derive capBase from opBase - capLength.
        const uint8_t *cap =
            (op && cb[0x630] >= 0x20U) ? (const_cast<const uint8_t *>(op) - cb[0x630]) : nullptr;
        const auto *cmdRing =
            *reinterpret_cast<const volatile uint8_t *const volatile *>(cb + 0xf48);
        const uint32_t crSt =
            cmdRing ? *reinterpret_cast<const volatile uint32_t *>(cmdRing + 0xcU) : 0xffffffffU;
        uint32_t cmd = 0, sts = 0, mfi = 0, iman = 0;
        uint64_t crcr = 0, erdp = 0;
        if (op) {
          cmd = *reinterpret_cast<const volatile uint32_t *>(op + kXhciOpUsbCmd);
          sts = *reinterpret_cast<const volatile uint32_t *>(op + kXhciOpUsbSts);
          crcr = splitRead64(const_cast<const uint8_t *>(op), kXhciOpCrcr);
        }
        if (cap) {
          const uint32_t rts =
              *reinterpret_cast<const volatile uint32_t *>(cap + kXhciRtsOff) & ~0x1fU;
          if (rts != 0U && rts <= kXusbHcdSize - (kXhciRtsIr0Base + 0x20U)) {
            const uint8_t *ir0 = cap + rts + kXhciRtsIr0Base;
            mfi = *reinterpret_cast<const volatile uint32_t *>(cap + rts + kXhciRtsMfIndex);
            iman = *reinterpret_cast<const volatile uint32_t *>(ir0 + kXhciIrIman);
            erdp = splitRead64(ir0, kXhciIrErdp);
          }
        }
        USB_LOG("raisePower(2) #%u -> 0x%x (s2a8=%llu s2b0=%u cr=%u cmd=0x%x sts=0x%x crcr=0x%llx mfi=0x%x iman=0x%x erdp=0x%llx irq=%u)\n",
                n, static_cast<unsigned>(rc),
                static_cast<unsigned long long>(s2a8), s2b0, crSt,
                cmd, sts, static_cast<unsigned long long>(crcr),
                mfi, iman, static_cast<unsigned long long>(erdp),
                orin_usb_xhci_irq_count);
      }
    } else if (newState == 3UL && rc == kIOReturnSuccess && !fRaise3OkLogged) {
      fRaise3OkLogged = true;
      USB_LOG("raisePower(3) -> 0x0 (s2a8=%llu s2b0=%u fails=%u irq=%u)\n",
              static_cast<unsigned long long>(s2a8), s2b0,
              fRaise2FailCount, orin_usb_xhci_irq_count);
      if (gMbox.bar2.base != nullptr) {
        const Status msgSt =
            mboxSend(gMbox.bar2.io(), {kMboxCmdMsgEnabled, 0U}, 12500U, delayUsCallback, nullptr);
        if (msgSt == Status::Ok) {
          __atomic_fetch_add(&orin_usb_mbox_tx_count, 1U, __ATOMIC_RELAXED);
          USB_LOG("mbox MSG_ENABLED post-HCRST OK\n");
        } else {
          USB_LOG("mbox MSG_ENABLED post-HCRST warn (%u)\n", static_cast<unsigned>(msgSt));
        }
      }
    }
    return rc;
  }

  IOService *XHCI_CREATE_DEVICE(uint32_t speed, uint32_t routeString, uint32_t flags) override {
    IOService *dev = AppleUSBXHCI::XHCI_CREATE_DEVICE(speed, routeString, flags);
    USB_LOG("createDevice(sp=%u route=0x%x flags=0x%x) -> %s\n",
            speed, routeString, flags, dev ? "OK" : "NULL");
    return dev;
  }

  IOReturn XHCI_CREATE_PORTS() override {
    const auto *cb = reinterpret_cast<const volatile uint8_t *>(this);
    const uint32_t s2b0 = *reinterpret_cast<const volatile uint32_t *>(cb + 0x2b0);
    // Avoid permanently latching f544=1 with zero ports when called while the
    // controller is in exception state (s2b0 != 1); getNextProtocolCapability
    // returns nullptr unless s2b0 == 1. powerStateDidChangeTo(3) re-enters here
    // automatically once raisePower(2..3) succeeds with f544 still 0.
    if (s2b0 != 1U) {
      return kIOReturnNotReady;
    }
    const IOReturn rc = AppleUSBXHCI::XHCI_CREATE_PORTS();
    if (rc == kIOReturnSuccess) {
      USB_LOG("createPorts -> 0x%x (maxPorts=%u)\n",
              static_cast<unsigned>(rc),
              *reinterpret_cast<const volatile uint32_t *>(cb + 0x550));
    }
    return rc;
  }

  IOService *XHCI_CREATE_PORT(void *cap, uint32_t portNum, uint32_t portIdx) override {
    IOService *port = AppleUSBXHCI::XHCI_CREATE_PORT(cap, portNum, portIdx);
    // Apply Tegra234 USB 2.0 reset-coalescing timing ONLY to USB 2.0 ports so
    // USB 3.x SuperSpeed ports (AppleUSB30XHCIPort) keep native SS reset timing.
    if (port != nullptr && port->metaCast("AppleUSB20XHCIPort") != nullptr) {
      if (OSData *timing = OSData::withBytes(&kOrinUsb2PortTiming, sizeof(kOrinUsb2PortTiming))) {
        port->setProperty("port-timing", timing);
        timing->release();
      }
    }
    return port;
  }

  uint64_t XHCI_READ64(void *base, uint32_t offset) override {
    return splitRead64(base, offset);
  }

  void XHCI_WRITE64(void *base, uint32_t offset, uint64_t value) override {
    splitWrite64(base, offset, value);
  }
};

OSDefineMetaClassAndStructors(OrinUsbXhci, AppleUSBXHCI)

namespace {

void attachNubPower(OrinUsbXhciNub *nub) {
  static IOPMPowerState kStates[2] = {
      {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {1, kIOPMDeviceUsable, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0, 0},
  };
  IOService *platform = IOService::getPlatform();
  if (!nub || !platform) return;
  nub->PMinit();
  platform->joinPMtree(nub);
  if (nub->registerPowerDriver(nub, kStates, 2) == kIOReturnSuccess) {
    nub->makeUsable();
    nub->changePowerStateTo(1);
    nub->changePowerStateToPriv(1);
  }
}

void usbWorker(void *, wait_result_t) {
  // Power on XUSBA/XUSBC, enable XUSB clocks, and deassert padctl reset BEFORE
  // mapping or reading any XUSB/padctl MMIO (power-gated reads trigger EL3 RAS).
  uint32_t detectedFalcKhz = kDefaultFalconClockKhz;
  if (!ensureXusbPoweredAndClocked(&detectedFalcKhz)) {
    USB_LOG("XUSB power-gated, skipping MMIO\n");
    orin_usb_state = -10;
    thread_terminate(current_thread());
    return;
  }
  if (gArgs.falconClockKhz == 0U) {
    gArgs.falconClockKhz = detectedFalcKhz;
  }

  // Inspect VDD_3V3_PCIE (PH.04) and, when bringing up host mode, assert
  // bluetooth_en (PAC.02) early so M.2 Key-E RTL8852BE BT (13d3:3570) powers
  // up on usb2-1 (port[6]) before AppleUSBXHCI enumerates ports.
  configureBluetoothEnableGpio(gArgs.enableHost && gArgs.enableBtGpio);

  MmIoWindow hcd, fpci, bar2, padctl, ao, smmu, smmu1;
  if (!hcd.open(kXusbHcdBase, kXusbHcdSize) ||
      !fpci.open(kXusbFpciBase, kXusbFpciSize) ||
      !bar2.open(kXusbBar2Base, kXusbBar2Size) ||
      !padctl.open(kXusbPadctlBase, kXusbPadctlSize) ||
      !ao.open(kXusbPadctlAoBase, kXusbPadctlAoSize) ||
      !smmu.open(kSmmuNiso1Base, kSmmuNiso1MapSize) ||
      !smmu1.open(kSmmuNiso1Inst1Base, kSmmuNiso1MapSize)) {
    USB_LOG("MMIO map failed\n");
    orin_usb_state = -1;
    hcd.close(); fpci.close(); bar2.close(); padctl.close(); ao.close(); smmu.close(); smmu1.close();
    thread_terminate(current_thread());
    return;
  }

  // Strictly read-only telemetry pass first (safe for orin-usb-probe=1).
  XhciSnapshot xhciSnap = {};
  bool xhciOk = (readXhciSnapshot(hcd.io(), &xhciSnap) == Status::Ok);
  // After a fresh unpowergate, Falcon IFR ROM may need up to 200 ms to populate cap/op regs.
  if (gArgs.enableHost && !xhciOk) {
    for (uint32_t i = 0; i < 200U && !xhciOk; ++i) {
      IOSleep(1);
      xhciOk = (readXhciSnapshot(hcd.io(), &xhciSnap) == Status::Ok);
    }
  }
  PadctlSnapshot padSnap = {};
  const bool padOk = (readPadctlSnapshot(padctl.io(), ao.io(), &padSnap) == Status::Ok);
  SmmuStreamReport smmuRep = inspectSmmuStream(smmu.io(), kXusbHostStreamId);
  SmmuStreamReport smmuRep1 = inspectSmmuStream(smmu1.io(), kXusbHostStreamId);
  orin_usb_smmu_action = static_cast<uint32_t>(smmuRep.action);
  if (xhciOk) {
    orin_usb_cap_ver = (uint32_t(xhciSnap.cap.hciVersion) << 16) | xhciSnap.cap.capLength;
    orin_usb_hcsparams1 = xhciSnap.cap.hcsParams1;
  }

  uint32_t cfg1 = 0, cfg4 = 0, cfg7 = 0, axiCfg = 0;
  uint32_t mboxCmd = 0, mboxOwner = 0, smiIntr = 0;
  MmIoWindow::read32Fn(&fpci, kFpciCfg1, &cfg1);
  MmIoWindow::read32Fn(&fpci, kFpciCfg4, &cfg4);
  MmIoWindow::read32Fn(&fpci, kFpciCfg7, &cfg7);
  MmIoWindow::read32Fn(&fpci, kFpciCfgAxiCfg, &axiCfg);
  MmIoWindow::read32Fn(&bar2, kBar2AruMboxCmd, &mboxCmd);
  MmIoWindow::read32Fn(&bar2, kBar2AruMboxOwner, &mboxOwner);
  MmIoWindow::read32Fn(&bar2, kBar2AruSmiIntr, &smiIntr);

  logSnapshot(gArgs.enableHost ? "probe" : "ro-probe",
              xhciSnap, xhciOk, padSnap, padOk, smmuRep,
              cfg1, cfg4, cfg7, axiCfg, mboxCmd, mboxOwner, smiIntr);
  USB_LOG("%s smmu1@0x%llx=0x%x idr0=0x%x scr0=0x%x gfsr=0x%x slot=%u matches=%u\n",
          gArgs.enableHost ? "probe" : "ro-probe",
          static_cast<unsigned long long>(kSmmuNiso1Inst1Base),
          static_cast<unsigned>(smmuRep1.action), smmuRep1.idr0, smmuRep1.scr0,
          smmuRep1.gfsr, smmuRep1.matchedSlot, smmuRep1.matchCount);

  if (!gArgs.enableHost) {
    orin_usb_state = xhciOk ? 1 : -10;
    hcd.close(); fpci.close(); bar2.close(); padctl.close(); ao.close(); smmu.close(); smmu1.close();
    thread_terminate(current_thread());
    return;
  }

  if (!xhciOk) {
    USB_LOG("aborting: XHCI controller not powered/clocked\n");
    orin_usb_state = -10;
    hcd.close(); fpci.close(); bar2.close(); padctl.close(); ao.close(); smmu.close(); smmu1.close();
    thread_terminate(current_thread());
    return;
  }

  // SMMU-500 smmu_niso1 spans two interleaved instances (0x08000000 and 0x07000000).
  // Bypass SID 0x0e on both while preserving unrelated streams (e.g., SID 0x05 RTL8125).
  if (gArgs.allowSmmuBypass) {
    const Status smmuSt0 = configureSmmuStreamBypass(smmu.io(), kXusbHostStreamId, &smmuRep);
    const Status smmuSt1 = configureSmmuStreamBypass(smmu1.io(), kXusbHostStreamId, &smmuRep1);
    orin_usb_smmu_action = static_cast<uint32_t>(smmuRep.action);
    if (smmuSt0 != Status::Ok || smmuSt1 != Status::Ok) {
      USB_LOG("SMMU SID 0x%x bypass failed (inst0 st=%u act=%u gfsr=0x%x; inst1 st=%u act=%u gfsr=0x%x)\n",
              kXusbHostStreamId,
              static_cast<unsigned>(smmuSt0), static_cast<unsigned>(smmuRep.action), smmuRep.gfsr,
              static_cast<unsigned>(smmuSt1), static_cast<unsigned>(smmuRep1.action), smmuRep1.gfsr);
      orin_usb_state = -11;
      hcd.close(); fpci.close(); bar2.close(); padctl.close(); ao.close(); smmu.close(); smmu1.close();
      thread_terminate(current_thread());
      return;
    }
    USB_LOG("SMMU SID 0x%x ready (0x%llx: act=%u slot=%u exids=%u; 0x%llx: act=%u slot=%u exids=%u)\n",
            kXusbHostStreamId,
            static_cast<unsigned long long>(kSmmuNiso1Base),
            static_cast<unsigned>(smmuRep.action), smmuRep.matchedSlot, smmuRep.exids,
            static_cast<unsigned long long>(kSmmuNiso1Inst1Base),
            static_cast<unsigned>(smmuRep1.action), smmuRep1.matchedSlot, smmuRep1.exids);
  } else {
    const bool ok0 = (smmuRep.action == SmmuStreamAction::GlobalBypass ||
                      smmuRep.action == SmmuStreamAction::MatchedBypass ||
                      smmuRep.action == SmmuStreamAction::UnmatchedBypass);
    const bool ok1 = (smmuRep1.action == SmmuStreamAction::GlobalBypass ||
                      smmuRep1.action == SmmuStreamAction::MatchedBypass ||
                      smmuRep1.action == SmmuStreamAction::UnmatchedBypass);
    if (!ok0 || !ok1) {
      USB_LOG("SMMU SID 0x%x not bypassed and bypass writes disabled (act0=%u act1=%u)\n",
              kXusbHostStreamId,
              static_cast<unsigned>(smmuRep.action),
              static_cast<unsigned>(smmuRep1.action));
      orin_usb_state = -11;
      hcd.close(); fpci.close(); bar2.close(); padctl.close(); ao.close(); smmu.close(); smmu1.close();
      thread_terminate(current_thread());
      return;
    }
  }
  smmu.close();
  smmu1.close();

  // Power-cycle XUSBC/XUSBA so Falcon IFR 80.05 boots cleanly (matching UEFI & Linux),
  // while preserving/restoring UEFI's fuse-calibrated PADCTL + 3.3V VREG state.
  uint32_t sts = 0;
  bool ready = false;
  if (gArgs.pgReset) {
    hcd.close();
    fpci.close();
    bar2.close();
    if (!powerCycleXusbDomains()) {
      USB_LOG("aborting: XUSB pg-cycle failed\n");
      orin_usb_state = -10;
      padctl.close();
      ao.close();
      thread_terminate(current_thread());
      return;
    }
    if (!hcd.open(kXusbHcdBase, kXusbHcdSize) ||
        !fpci.open(kXusbFpciBase, kXusbFpciSize) ||
        !bar2.open(kXusbBar2Base, kXusbBar2Size)) {
      USB_LOG("MMIO remap after pg-cycle failed\n");
      orin_usb_state = -1;
      hcd.close(); fpci.close(); bar2.close(); padctl.close(); ao.close();
      thread_terminate(current_thread());
      return;
    }
    if (gArgs.initPadctl && padOk) {
      restorePadctlHostSnapshot(padctl, padSnap);
    }
  } else if (gArgs.initPadctl && padOk) {
    applyPadctlHostInit(padctl, padSnap);
  }
  programFpciAndWaitFalcon(fpci, hcd, &xhciSnap, &ready, &sts);
  if (ready && gArgs.runSelftest) {
    runBareMetalControlProbe(hcd, bar2, xhciSnap);
    if (gArgs.pgReset) {
      hcd.close();
      fpci.close();
      bar2.close();
      if (!powerCycleXusbDomains() ||
          !hcd.open(kXusbHcdBase, kXusbHcdSize) ||
          !fpci.open(kXusbFpciBase, kXusbFpciSize) ||
          !bar2.open(kXusbBar2Base, kXusbBar2Size)) {
        USB_LOG("aborting: post-selftest pg-cycle/remap failed\n");
        orin_usb_state = -10;
        hcd.close(); fpci.close(); bar2.close(); padctl.close(); ao.close();
        thread_terminate(current_thread());
        return;
      }
      if (gArgs.initPadctl && padOk) {
        restorePadctlHostSnapshot(padctl, padSnap);
      }
      programFpciAndWaitFalcon(fpci, hcd, &xhciSnap, &ready, &sts);
    }
  }
  fpci.close();
  padctl.close();
  ao.close();

  uint32_t falcCtl = 0;
  if (bar2CsbRead32(bar2.io(), kCsbFalcCpuCtl, &falcCtl) == Status::Ok) {
    orin_usb_falc_cpuctl = falcCtl;
  }
  // Release probe HCD mapping before AppleUSBXHCI maps it through the nub.
  hcd.close();

  if (!ready) {
    USB_LOG("XHCI CNR timeout (sts=0x%x falc_cpuctl=0x%x)\n", sts, falcCtl);
    orin_usb_state = -12;
    bar2.close();
    thread_terminate(current_thread());
    return;
  }
  USB_LOG("Falcon ready (sts=0x%x cpuctl=0x%x)\n", sts, falcCtl);

  // Hand BAR2 ownership to the Falcon mailbox service.
  gMbox.bar2 = bar2;
  bar2 = {};
  gMbox.falconClockKhz = gArgs.falconClockKhz;
  __atomic_store_n(&gMbox.stop, 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&gMbox.pending, 0U, __ATOMIC_RELEASE);
  __atomic_store_n(&gMbox.exited, 0U, __ATOMIC_RELEASE);

  uint32_t rb = 0;
  uint64_t rt = 0;
  const IOReturn mboxIr = armcpu_spi_attach(kXusbMboxIntid, false, mboxIsrBridge, &gMbox, &rb, &rt);
  if (mboxIr == kIOReturnSuccess) {
    __atomic_store_n(&gMbox.spiAttached, 1U, __ATOMIC_RELEASE);
    USB_LOG("mbox irq INTID %u attached rb=0x%x rt=0x%llx\n",
            kXusbMboxIntid, rb, static_cast<unsigned long long>(rt));
  } else {
    USB_LOG("mbox armcpu_spi_attach(%u) failed (0x%x); continuing without IRQ\n",
            kXusbMboxIntid, static_cast<unsigned>(mboxIr));
  }

  thread_t mboxThread = nullptr;
  if (kernel_thread_start(mboxWorkerThread, &gMbox, &mboxThread) == KERN_SUCCESS) {
    thread_deallocate(mboxThread);
  } else {
    USB_LOG("mbox worker thread failed; continuing\n");
    __atomic_store_n(&gMbox.exited, 1U, __ATOMIC_RELEASE);
  }

  // Enable Falcon firmware messages (warn only on timeout/busy so UEFI-init XHCI still runs).
  const MboxMsg enableMsg = {kMboxCmdMsgEnabled, 0U};
  const Status msgSt = mboxSend(gMbox.bar2.io(), enableMsg, 12500U, delayUsCallback, nullptr);
  if (msgSt == Status::Ok) {
    __atomic_fetch_add(&orin_usb_mbox_tx_count, 1U, __ATOMIC_RELAXED);
    USB_LOG("mbox MSG_ENABLED OK\n");
  } else {
    USB_LOG("mbox MSG_ENABLED skipped/warn (%u)\n", static_cast<unsigned>(msgSt));
  }

  // Load AppleUSBXHCI (prelinked in macos-27.3-26C5035r) before registering subclasses.
  const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.driver.usb.AppleUSBXHCI");
  if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) {
    USB_LOG("AppleUSBXHCI kext load failed (0x%x)\n", static_cast<unsigned>(loaded));
    orin_usb_state = -13;
    stopMboxService();
    thread_terminate(current_thread());
    return;
  }

  void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
  if (!handle) {
    orin_usb_state = -14;
    stopMboxService();
    thread_terminate(current_thread());
    return;
  }
  orin_usb_xhci_static_init();
  if (OSMetaClass::postModLoad(handle)) {
    orin_usb_state = -15;
    stopMboxService();
    thread_terminate(current_thread());
    return;
  }

  IOService *parent = IOService::getPlatform();
  OrinUsbXhciNub *nub = OSTypeAlloc(OrinUsbXhciNub);
  OrinUsbXhci *controller = OSTypeAlloc(OrinUsbXhci);
  bool nubAttached = false;
  bool nubPmInit = false;
  bool ctrlAttached = false;

  if (!parent || !nub || !nub->initWithHardware() || !controller || !controller->init(nullptr)) {
    orin_usb_state = -16;
  } else if (!(nubAttached = nub->attach(parent))) {
    orin_usb_state = -17;
  } else {
    attachNubPower(nub);
    nubPmInit = true;
    nub->registerService();
    if (!(ctrlAttached = controller->attach(nub))) {
      orin_usb_state = -18;
    } else if (!controller->start(nub)) {
      orin_usb_state = -19;
    } else {
      controller->registerService();
      controller->retain();
      orin_usb_xhci_controller = controller;
      orin_usb_state = 2;
      const unsigned pmTreeOn = (&armdt_platform_pm_tree && armdt_platform_pm_tree != 0U) ? 1U : 0U;
      USB_LOG("ready (AppleUSBXHCI active on 0x%llx INTID %u/%u pm_tree=%u)\n",
              static_cast<unsigned long long>(kXusbHcdBase), kXusbXhciIntid, kXusbMboxIntid, pmTreeOn);
    }
  }

  if (orin_usb_state != 2) {
    USB_LOG("not started (%d)\n", orin_usb_state);
    if (ctrlAttached) controller->detach(nub);
    if (nubPmInit) nub->PMstop();
    if (nubAttached) nub->detach(parent);
    stopMboxService();
  } else {
    IOSleep(5000);
    logPostStartDiag(controller, gArgs.verboseDiag);
  }
  OSSafeReleaseNULL(controller);
  OSSafeReleaseNULL(nub);
  thread_terminate(current_thread());
}

} // namespace

extern "C" void orin_usb_xhci_probe(void) {
  unsigned usbEnabled = 0;
  unsigned probeOnly = 0;
  PE_parse_boot_argn("usb", &usbEnabled, sizeof(usbEnabled));
  PE_parse_boot_argn("orin-usb-probe", &probeOnly, sizeof(probeOnly));
  if (usbEnabled != 1U && probeOnly != 1U) return;

  unsigned allowBypass = 1U;
  PE_parse_boot_argn("orin-usb-smmu-bypass", &allowBypass, sizeof(allowBypass));
  unsigned initPadctl = 1U;
  PE_parse_boot_argn("orin-usb-padctl-init", &initPadctl, sizeof(initPadctl));
  unsigned pgReset = 1U;
  PE_parse_boot_argn("orin-usb-pg-reset", &pgReset, sizeof(pgReset));
  unsigned enableBtGpio = 1U;
  PE_parse_boot_argn("orin-usb-bt-en", &enableBtGpio, sizeof(enableBtGpio));
  unsigned runSelftest = 0U;
  PE_parse_boot_argn("orin-usb-selftest", &runSelftest, sizeof(runSelftest));
  unsigned verboseDiag = 0U;
  PE_parse_boot_argn("orin-usb-diag", &verboseDiag, sizeof(verboseDiag));
  unsigned falcKhz = 0U;
  PE_parse_boot_argn("orin-usb-falc-khz", &falcKhz, sizeof(falcKhz));

  gArgs.enableHost = (usbEnabled == 1U);
  gArgs.allowSmmuBypass = (allowBypass != 0U);
  gArgs.initPadctl = (initPadctl != 0U);
  gArgs.pgReset = (pgReset != 0U);
  gArgs.enableBtGpio = (enableBtGpio != 0U);
  gArgs.runSelftest = (runSelftest == 1U);
  gArgs.verboseDiag = (verboseDiag == 1U);
  gArgs.falconClockKhz = falcKhz;

  thread_t thread = nullptr;
  if (kernel_thread_start(usbWorker, nullptr, &thread) == KERN_SUCCESS) {
    thread_deallocate(thread);
  }
}
