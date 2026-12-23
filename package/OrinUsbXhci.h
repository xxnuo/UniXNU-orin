// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Host-testable Tegra234 XUSB XHCI, FPCI, BAR2/CSB, Falcon mailbox, padctl,
// and SMMU-500 stream 0x0e bypass core for Jetson AGX Orin 64G.
//
// No STL, exceptions, or RTTI so this header compiles identically under XNU
// kernel clang (-mgeneral-regs-only) and host clang++/g++ -std=c++17 -Werror.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace orin_usb {

// Verified Jetson AGX Orin 64G (p3737-0000+p3701-0005, tegra234) hardware map.
static constexpr uint64_t kXusbHcdBase = 0x03610000ULL;
static constexpr uint64_t kXusbHcdSize = 0x00040000ULL; // 256 KiB

static constexpr uint64_t kXusbFpciBase = 0x03600000ULL;
static constexpr uint64_t kXusbFpciSize = 0x00010000ULL; // 64 KiB

static constexpr uint64_t kXusbBar2Base = 0x03650000ULL;
static constexpr uint64_t kXusbBar2Size = 0x00010000ULL; // 64 KiB

static constexpr uint64_t kXusbPadctlBase = 0x03520000ULL;
static constexpr uint64_t kXusbPadctlSize = 0x00020000ULL; // 128 KiB
static constexpr uint64_t kXusbPadctlAoBase = 0x03540000ULL;
static constexpr uint64_t kXusbPadctlAoSize = 0x00010000ULL; // 64 KiB

// Tegra234 Main GPIO (gpio@2200000: reg-names = "security", "gpio") and
// pinmux (pinmux@2430000, spi5_mosi_pac2 @ +0x18050 -> phys 0x02448050).
// Verified against live Orin DT (p3737-0000+p3701-0005), gpio-tegra186.c,
// and pinctrl-tegra234.c.
static constexpr uint64_t kTegraGpioMainSecBase = 0x02200000ULL;
static constexpr uint64_t kTegraGpioMainSecSize = 0x00010000ULL; // 64 KiB
static constexpr uint64_t kTegraGpioMainBase = 0x02210000ULL;
static constexpr uint64_t kTegraGpioMainSize = 0x00010000ULL; // 64 KiB
static constexpr uint64_t kTegraPinmuxPac2PageBase = 0x02448000ULL;
static constexpr uint64_t kTegraPinmuxPac2PageSize = 0x00004000ULL; // 16 KiB page
static constexpr uint32_t kTegraPinmuxPac2Offset = 0x0050U;         // 0x02430000 + 0x18050

// Live Orin DT gpio@2200000/bluetooth_en hog: TEGRA234_MAIN_GPIO(AC, 2) = 0xa2 (output-high).
// gpio-tegra186.c: TEGRA234_MAIN_GPIO_PORT(AC, bank=0, port=1, pins=8).
static constexpr uint32_t kBtEnGpioBank = 0U;
static constexpr uint32_t kBtEnGpioPort = 1U;
static constexpr uint32_t kBtEnGpioPin = 2U;

// Live Orin DT regulator-vdd-3v3-pcie (VDD_3V3_PCIE): TEGRA234_MAIN_GPIO(H, 4) = 0x3c.
// gpio-tegra186.c: TEGRA234_MAIN_GPIO_PORT(H, bank=4, port=1, pins=8).
static constexpr uint32_t kPcie3v3GpioBank = 4U;
static constexpr uint32_t kPcie3v3GpioPort = 1U;
static constexpr uint32_t kPcie3v3GpioPin = 4U;

// Tegra186/234 GPIO security and control register offsets/bits (gpio-tegra186.c).
static constexpr uint32_t kGpioVmOff = 0x00U;
static constexpr uint32_t kGpioVmRwMask = 0x03U;
static constexpr uint32_t kGpioScrOff = 0x04U;
static constexpr uint32_t kGpioScrSecWen = 1U << 28;
static constexpr uint32_t kGpioScrSecRen = 1U << 27;
static constexpr uint32_t kGpioScrSecG1w = 1U << 9;
static constexpr uint32_t kGpioScrSecG1r = 1U << 1;
static constexpr uint32_t kGpioEnableConfigOff = 0x00U;
static constexpr uint32_t kGpioEnableBit = 1U << 0;
static constexpr uint32_t kGpioOutBit = 1U << 1;
static constexpr uint32_t kGpioInputOff = 0x08U;
static constexpr uint32_t kGpioInputHighBit = 1U << 0;
static constexpr uint32_t kGpioOutputControlOff = 0x0cU;
static constexpr uint32_t kGpioOutputFloatedBit = 1U << 0;
static constexpr uint32_t kGpioOutputValueOff = 0x10U;
static constexpr uint32_t kGpioOutputHighBit = 1U << 0;

// Tegra234 pinmux register bitfields for spi5_mosi_pac2 (pinctrl-tegra234.c).
static constexpr uint32_t kPinmuxPmMask = 0x3U << 0;
static constexpr uint32_t kPinmuxPmRsvd3 = 0x3U << 0;
static constexpr uint32_t kPinmuxPupdMask = 0x3U << 2;
static constexpr uint32_t kPinmuxPupdPullUp = 0x2U << 2;
static constexpr uint32_t kPinmuxTristateBit = 1U << 4;
static constexpr uint32_t kPinmuxEInputBit = 1U << 6;
static constexpr uint32_t kPinmuxLpdrBit = 1U << 8;
static constexpr uint32_t kPinmuxSfioSelBit = 1U << 10;

// Shared non-ISO SMMU-500 smmu_niso1 (also hosts PCIe C1 RTL8125 SID 0x05).
// Global regs + SMR[0..127] + S2CR[0..127] reside within the first 4 KiB; map 64 KiB.
static constexpr uint64_t kSmmuNiso1Base = 0x08000000ULL;
static constexpr uint64_t kSmmuNiso1Inst1Base = 0x07000000ULL;
static constexpr uint64_t kSmmuNiso1MapSize = 0x00010000ULL;
static constexpr uint16_t kXusbHostStreamId = 0x0eU; // TEGRA234_SID_XUSB_HOST

// GICv3 interrupts (SPI + 32 = INTID), PMC wake source, and BPMP IDs
// (verified in tegra234-powergate.h, tegra234-clock.h, tegra234-reset.h).
static constexpr uint32_t kXusbXhciIntid = 195U; // SPI 163: xhci-hcd
static constexpr uint32_t kXusbMboxIntid = 196U; // SPI 164: mailbox / 3610000.usb
static constexpr uint32_t kXusbPmcWake = 76U;
static constexpr uint32_t kPdXusba = 10U;          // TEGRA234_POWER_DOMAIN_XUSBA (SS)
static constexpr uint32_t kPdXusbc = 12U;          // TEGRA234_POWER_DOMAIN_XUSBC (Host)
static constexpr uint32_t kResetXusbPadctl = 114U; // TEGRA234_RESET_XUSB_PADCTL
static constexpr uint32_t kClkClkM = 14U;          // TEGRA234_CLK_CLK_M (xusb_hs_src)
static constexpr uint32_t kClkPllE = 100U;         // TEGRA234_CLK_PLLE
static constexpr uint32_t kClkUtmipPll = 103U;     // TEGRA234_CLK_UTMIP_PLL (pll_u_480m)
static constexpr uint32_t kClkUsb2Trk = 165U;      // TEGRA234_CLK_USB2_TRK
static constexpr uint32_t kClkXusbCoreHost = 267U; // TEGRA234_CLK_XUSB_CORE_HOST
static constexpr uint32_t kClkXusbCoreSs = 268U;   // TEGRA234_CLK_XUSB_CORE_SS
static constexpr uint32_t kClkXusbFalcon = 269U;   // TEGRA234_CLK_XUSB_FALCON
static constexpr uint32_t kClkXusbFs = 272U;       // TEGRA234_CLK_XUSB_FS
static constexpr uint32_t kClkXusbSs = 275U;       // TEGRA234_CLK_XUSB_SS
// p3737-0000+p3701 host ports: usb2-{1,2,3} (usb2-0 is OTG/device) and
// usb3-{0,2} (companions of usb2-1 and usb2-3; usb3-1 belongs to OTG usb2-0).
static constexpr uint32_t kOrinHostUsb2Mask = (1U << 1) | (1U << 2) | (1U << 3);
// Live Orin DT maps usb3-0->usb2-2, usb3-1->usb2-3, usb3-2->usb2-0 (elpg1=0xe00 leaves usb3-3 unused).
static constexpr uint32_t kOrinHostUsb3Mask = (1U << 0) | (1U << 1) | (1U << 2);
static constexpr uint32_t kDefaultFalconClockKhz = 408000U;

// AppleUSBHostController::maxPowerState() on macOS 27.3 (26C5035r).
static constexpr uint32_t kUsbHostPowerStateOn = 3U;
static constexpr uint32_t kXusbDmaMaskBits = 40U;

// FPCI CFG registers (xhci-tegra.c).
enum FpciReg : uint32_t {
  kFpciCfg1 = 0x004U,
  kFpciCfg4 = 0x010U, // BAR0 (HCD)
  kFpciCfg7 = 0x01cU, // BAR2
  kFpciCfgAxiCfg = 0x0f8U,
};

static constexpr uint32_t kXusbAxiCfgValue = 0x5U;

static constexpr uint32_t kXusbIoSpaceEn = 1U << 0;
static constexpr uint32_t kXusbMemSpaceEn = 1U << 1;
static constexpr uint32_t kXusbBusMasterEn = 1U << 2;
static constexpr uint32_t kXusbCfg1EnableMask = kXusbIoSpaceEn | kXusbMemSpaceEn | kXusbBusMasterEn;
static constexpr uint32_t kXusbBaseAddrShift = 15U;
static constexpr uint32_t kXusbBaseAddrMask = 0x1ffffU << kXusbBaseAddrShift; // 0xffff8000
static constexpr uint32_t kXusbBase2AddrShift = 16U;
static constexpr uint32_t kXusbBase2AddrMask = 0xffffU << kXusbBase2AddrShift; // 0xffff0000

// BAR2 ARU / mailbox / CSB registers (tegra234_soc uses BAR2 ops, has_ipfs = false).
enum Bar2Reg : uint32_t {
  kBar2AruMboxCmd = 0x004U,
  kBar2AruMboxDataIn = 0x008U,
  kBar2AruMboxDataOut = 0x00cU,
  kBar2AruMboxOwner = 0x010U,
  kBar2AruSmiIntr = 0x014U,
  kBar2AruFwScratchData0 = 0x01cU,
  kBar2AruC11CsbRange = 0x09cU,
  kBar2AruFwScratch = 0x1000U,
  kBar2CsbBaseAddr = 0x2000U,
};

// Falcon CSB register offsets (accessed via BAR2 C11_CSBRANGE window).
static constexpr uint32_t kCsbPageSelectShift = 9U;
static constexpr uint32_t kCsbPageSelectMask = 0x7fffffU;
static constexpr uint32_t kCsbPageOffsetMask = 0x1ffU;
static constexpr uint32_t kCsbFalcCpuCtl = 0x000100U;
static constexpr uint32_t kCsbFalcBootVec = 0x000104U;
static constexpr uint32_t kCsbAruScratch0 = 0x100100U;
static constexpr uint32_t kCsbAruScratch1 = 0x100104U;
static constexpr uint32_t kCsbMpIloadBaseLo = 0x101a04U;
static constexpr uint32_t kFalcCpuCtlStartCpu = 1U << 1;
static constexpr uint32_t kFalcCpuCtlHalted = 1U << 4;
static constexpr uint32_t kFalcCpuCtlStopped = 1U << 5;

// Mailbox command / owner / SMI interrupt bits (xhci-tegra.c).
static constexpr uint32_t kMboxDestFalc = 1U << 27;
static constexpr uint32_t kMboxDestPme = 1U << 28;
static constexpr uint32_t kMboxDestSmi = 1U << 29;
static constexpr uint32_t kMboxDestXhci = 1U << 30;
static constexpr uint32_t kMboxIntEn = 1U << 31;

static constexpr uint32_t kMboxDataShift = 0U;
static constexpr uint32_t kMboxDataMask = 0x00ffffffU;
static constexpr uint32_t kMboxTypeShift = 24U;
static constexpr uint32_t kMboxTypeMask = 0xffU;

static constexpr uint32_t kMboxOwnerNone = 0U;
static constexpr uint32_t kMboxOwnerFw = 1U;
static constexpr uint32_t kMboxOwnerSw = 2U;

static constexpr uint32_t kMboxSmiIntrFwHang = 1U << 1;
static constexpr uint32_t kMboxSmiIntrEn = 1U << 3;

enum MboxCmd : uint32_t {
  kMboxCmdMsgEnabled = 1U,
  kMboxCmdIncFalcClock = 2U,
  kMboxCmdDecFalcClock = 3U,
  kMboxCmdIncSspiClock = 4U,
  kMboxCmdDecSspiClock = 5U,
  kMboxCmdSetBw = 6U,
  kMboxCmdSetSsPwrGating = 7U,
  kMboxCmdSetSsPwrUngating = 8U,
  kMboxCmdSaveDfeCtleCtx = 9U,
  kMboxCmdAirplaneModeEnabled = 10U,
  kMboxCmdAirplaneModeDisabled = 11U,
  kMboxCmdStartHsicIdle = 12U,
  kMboxCmdStopHsicIdle = 13U,
  kMboxCmdDbcWakeStack = 14U,
  kMboxCmdHsicPretendConnect = 15U,
  kMboxCmdResetSspi = 16U,
  kMboxCmdDisableSsLfpsDetection = 17U,
  kMboxCmdEnableSsLfpsDetection = 18U,
  kMboxCmdAck = 128U,
  kMboxCmdNak = 129U,
};

// XUSB PADCTL & AO offsets (xusb-tegra186.c, tegra234_xusb_padctl_soc).
enum PadctlReg : uint32_t {
  kPadctlUsb2PadMux = 0x004U,
  kPadctlUsb2PortCap = 0x008U,
  kPadctlSsPortCap = 0x00cU,
  kPadctlUsb2OcMap = 0x010U,
  kPadctlSsOcMap = 0x014U,
  kPadctlVbusOcMap = 0x018U,
  kPadctlOcDet = 0x01cU,
  kPadctlElpgProgram = 0x020U,
  kPadctlElpgProgram1 = 0x024U,
  kPadctlSsPortCfg = 0x02cU,
  kPadctlUsb2BiasCtl0 = 0x284U,
  kPadctlUsb2BiasCtl1 = 0x288U,
  kPadctlUsb2BiasCtl2 = 0x28cU,
  kPadctlUsb2VbusId = 0x360U,
};

static inline uint32_t padctlUsb2BatChrgOtgCtl1(uint32_t idx) { return 0x084U + idx * 0x40U; }
static inline uint32_t padctlUsb2OtgCtl0(uint32_t idx) { return 0x088U + idx * 0x40U; }
static inline uint32_t padctlUsb2OtgCtl1(uint32_t idx) { return 0x08cU + idx * 0x40U; }
static inline uint32_t padctlUsb2OtgCtl3(uint32_t idx) { return 0x094U + idx * 0x40U; }
static inline uint32_t padctlAoUtmipSavedState(uint32_t idx) { return 0x070U + idx * 4U; }
static inline uint32_t padctlAoUtmipPadCfg(uint32_t idx) { return 0x130U + idx * 4U; }

static constexpr uint32_t kPadctlPortCount = 4U;
static constexpr uint32_t kPadctlUsb2MuxXusb = 1U;
static constexpr uint32_t kPadctlPortCapDisabled = 0U;
static constexpr uint32_t kPadctlPortCapHost = 1U;
static constexpr uint32_t kPadctlPortCapDevice = 2U;
static constexpr uint32_t kPadctlPortCapOtg = 3U;
static constexpr uint32_t kPadctlBatChrgPdVreg = 1U << 6;
static constexpr uint32_t kPadctlBatChrgVregLevMask = 3U << 7;
static constexpr uint32_t kPadctlBatChrgVregLev2A = 3U << 7;
static constexpr uint32_t kPadctlBatChrgVregDirMask = 3U << 11;
static constexpr uint32_t kPadctlBatChrgVregDirOut = 2U << 11;
static constexpr uint32_t kPadctlUsb2OtgPd = 1U << 26;
static constexpr uint32_t kPadctlUsb2OtgPdZi = 1U << 29;
static constexpr uint32_t kPadctlUsb2OtgTermSel = 1U << 25;
static constexpr uint32_t kPadctlUsb2OtgLsRslewMask = 0xfU << 17;
static constexpr uint32_t kPadctlUsb2OtgLsFslewMask = 0xfU << 21;
static constexpr uint32_t kPadctlUsb2OtgLsSlew6 = (6U << 21) | (6U << 17);
static constexpr uint32_t kPadctlUsb2OtgPdDr = 1U << 2;
static constexpr uint32_t kPadctlBiasPadPd = 1U << 11;
static constexpr uint32_t kPadctlBiasDisconShift = 3U;
static constexpr uint32_t kPadctlBiasDisconMask = 7U << kPadctlBiasDisconShift;
static constexpr uint32_t kPadctlBiasTrkStartShift = 12U;
static constexpr uint32_t kPadctlBiasTrkStartMask = 0x7fU << kPadctlBiasTrkStartShift;
static constexpr uint32_t kPadctlBiasTrkDoneShift = 19U;
static constexpr uint32_t kPadctlBiasTrkDoneMask = 0x7fU << kPadctlBiasTrkDoneShift;
static constexpr uint32_t kPadctlBiasPdTrk = 1U << 26;
static constexpr uint32_t kPadctlBiasTrkCompleted = 1U << 31;
static constexpr uint32_t kPadctlBiasTrkHwMode = 1U << 0;
static constexpr uint32_t kPadctlBiasCyaTrkOnIdle = 1U << 31;
static constexpr uint32_t kPadctlVbusOverride = 1U << 14;
static inline uint32_t padctlSsElpgClampEn(uint32_t idx) { return 1U << (0U + idx * 3U); }
static inline uint32_t padctlSsElpgClampEnEarly(uint32_t idx) { return 1U << (1U + idx * 3U); }
static inline uint32_t padctlSsElpgVcoreDown(uint32_t idx) { return 1U << (2U + idx * 3U); }

// XHCI capability / operational / port registers (xHCI 1.1 Section 5).
enum XhciCapReg : uint32_t {
  kXhciCapLength = 0x00U,
  kXhciHcsParams1 = 0x04U,
  kXhciHcsParams2 = 0x08U,
  kXhciHcsParams3 = 0x0cU,
  kXhciHccParams1 = 0x10U,
  kXhciDbOff = 0x14U,
  kXhciRtsOff = 0x18U,
  kXhciHccParams2 = 0x1cU,
};

enum XhciOpReg : uint32_t {
  kXhciOpUsbCmd = 0x00U,
  kXhciOpUsbSts = 0x04U,
  kXhciOpPageSize = 0x08U,
  kXhciOpDnCtrl = 0x14U,
  kXhciOpCrcr = 0x18U,
  kXhciOpDcbaap = 0x30U,
  kXhciOpConfig = 0x38U,
  kXhciOpPortScBase = 0x400U,
};

enum XhciRtsReg : uint32_t {
  kXhciRtsMfIndex = 0x00U,
  kXhciRtsIr0Base = 0x20U,
  kXhciIrIman = 0x00U,
  kXhciIrImod = 0x04U,
  kXhciIrErstSz = 0x08U,
  kXhciIrErstBa = 0x10U,
  kXhciIrErdp = 0x18U,
};

static constexpr uint32_t kXhciStsHch = 1U << 0;
static constexpr uint32_t kXhciStsHse = 1U << 2;
static constexpr uint32_t kXhciStsEint = 1U << 3;
static constexpr uint32_t kXhciStsPcd = 1U << 4;
static constexpr uint32_t kXhciStsCnr = 1U << 11;
static constexpr uint32_t kXhciPortScCcs = 1U << 0;
static constexpr uint32_t kXhciPortScPed = 1U << 1;
static constexpr uint32_t kXhciPortScPp = 1U << 9;
static constexpr uint32_t kXhciPortScSpeedShift = 10U;
static constexpr uint32_t kXhciPortScSpeedMask = 0xfU;
static constexpr uint32_t kXhciMaxLogPorts = 16U;

// xHCI 1.2 Section 5.5.2.1 IMAN and 5.5.2.3.3 ERDP bits.
static constexpr uint32_t kXhciImanIp = 1U << 0; // RW1C Interrupt Pending
static constexpr uint32_t kXhciImanIe = 1U << 1; // RW Interrupt Enable
static constexpr uint64_t kXhciErdpEhb = 1ULL << 3; // RW1C Event Handler Busy
static constexpr uint64_t kXhciErdpAddrMask = ~15ULL;
static constexpr uint32_t kXhciSecMaxPasses = 16U;
static constexpr uint32_t kXhciSecActivePollUs = 500U;    // 2 kHz active (16x faster than 125 Hz HID)
static constexpr uint32_t kXhciSecIdlePollUs = 2000U;     // 2 ms idle (halves wake jitter vs 4 ms)
static constexpr uint32_t kXhciSecSafetyCheckMask = 0xfU; // safety check every 16th idle poll

// AppleUSBHostPort::start() reads a 28-byte "port-timing" OSData property
// (7 x uint32_t ms) before falling back to Apple Silicon DWC3 defaults
// {20, 10, 10, 100, 50, 10, 2}.
struct Usb2PortTiming {
  uint32_t resumeMs;
  uint32_t resumeRecoveryMs;
  uint32_t suspendMs;
  uint32_t powerOnStabilizeMs;
  uint32_t resetMs;
  uint32_t resetRecoveryMs;
  uint32_t setAddressRecoveryMs;
};
static_assert(sizeof(Usb2PortTiming) == 28U, "AppleUSBHostPort port-timing is 7 x uint32_t");

// Coalesces AppleUSB20XHCIPort::resetAndCreateDevice's 45 ms multi-PR loop into a
// single ~10.5 ms Tegra234 hardware PORTSC.PR pulse, followed by Linux-matching
// 50 ms U0 resetRecovery (Keep-Alive) and 20 ms setAddressRecovery.
static constexpr Usb2PortTiming kOrinUsb2PortTiming = {
    20U, 10U, 10U, 100U, 5U, 50U, 20U,
};

// SMMUv2 / ARM MMU-500 global registers (matching TegraNvmeCore.h).
enum SmmuReg : size_t {
  kSmmuScr0 = 0x0000U,
  kSmmuIdr0 = 0x0020U,
  kSmmuGfsr = 0x0048U,
  kSmmuSmrBase = 0x0800U,
  kSmmuS2crBase = 0x0c00U,
};

static constexpr uint32_t kSmmuScr0ClientPd = 1U << 0;
static constexpr uint32_t kSmmuScr0ExidEnable = 1U << 3;
static constexpr uint32_t kSmmuScr0Usfcfg = 1U << 10;
static constexpr uint32_t kSmmuIdr0Exids = 1U << 8;
static constexpr uint32_t kSmmuIdr0Sms = 1U << 27;
static constexpr uint32_t kSmmuSmrValid = 1U << 31;
static constexpr uint32_t kSmmuS2crExidValid = 1U << 10;
static constexpr uint32_t kSmmuS2crTypeMask = 3U << 16;
static constexpr uint32_t kSmmuS2crTypeTrans = 0U << 16;
static constexpr uint32_t kSmmuS2crTypeBypass = 1U << 16;
static constexpr uint32_t kSmmuS2crTypeFault = 2U << 16;

enum class Status : uint32_t {
  Ok = 0,
  BadArgument,
  OutOfBounds,
  Busy,
  Timeout,
  Ambiguous,
  Unsupported,
  IoError,
};

inline void fullBarrier() {
#if defined(__aarch64__)
  __asm__ volatile("dsb sy" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

// 32-bit-split 64-bit MMIO helpers (lo dword then hi dword, matching Linux xhci.h).
inline uint64_t splitRead64(const void *base, uint32_t offset) {
  if (!base || (offset & 3U) != 0U) return 0ULL;
  const volatile uint32_t *reg =
      reinterpret_cast<const volatile uint32_t *>(static_cast<const uint8_t *>(base) + offset);
  const uint32_t lo = reg[0];
  const uint32_t hi = reg[1];
  return uint64_t(lo) | (uint64_t(hi) << 32);
}

inline void splitWrite64(void *base, uint32_t offset, uint64_t value) {
  if (!base || (offset & 3U) != 0U) return;
  volatile uint32_t *reg =
      reinterpret_cast<volatile uint32_t *>(static_cast<uint8_t *>(base) + offset);
  reg[0] = uint32_t(value);
  reg[1] = uint32_t(value >> 32);
}

// Clear xHCI IMAN.IP (RW1C bit 0) while preserving IE (bit 1) and RsvdP bits.
// Returns true if IP was set and cleared.
inline bool clearImanPending(volatile uint32_t *irBase) {
  if (!irBase) return false;
  const uint32_t iman = irBase[kXhciIrIman / 4U];
  if ((iman & kXhciImanIp) == 0U) return false;
  irBase[kXhciIrIman / 4U] = iman;
  fullBarrier();
  return true;
}

struct SecondaryDrainResult {
  bool progressed;
  bool skipped;
  uint32_t passes;
  uint32_t drains;
  uint32_t ipClears;
  uint64_t erdpBefore;
  uint64_t erdpAfter;
};

inline bool secondaryInterrupterHasPending(uint32_t iman, uint64_t erdp) {
  return ((iman & kXhciImanIp) != 0U) || ((erdp & kXhciErdpEhb) != 0ULL);
}

// Drain a secondary xHCI interrupter (IR1) without busy-looping when ERDP does
// not advance. Per xHCI 1.2 Sec 4.17.5 (and matching AppleUSBXHCI's primary
// interrupt filter -> workloop action contract), when forceCheck is false and
// both IMAN.IP and ERDP.EHB are 0, skip invoking the handler altogether to
// avoid unnecessary workloop/MMIO churn. Otherwise clear IMAN.IP (RW1C) before
// invoking the workloop handler on each pass and break immediately if ERDP does
// not advance.
template <typename ReadImanFn, typename WriteImanFn, typename ReadErdpFn, typename HandlerFn>
inline SecondaryDrainResult drainSecondaryInterrupter(uint32_t maxPasses,
                                                      ReadImanFn readIman,
                                                      WriteImanFn writeIman,
                                                      ReadErdpFn readErdp,
                                                      HandlerFn invokeHandler,
                                                      bool forceCheck = true) {
  SecondaryDrainResult res = {};
  res.erdpBefore = readErdp();
  res.erdpAfter = res.erdpBefore;
  uint64_t passBefore = res.erdpBefore;
  for (uint32_t pass = 0U; pass < maxPasses; ++pass) {
    const uint32_t iman = readIman();
    if (pass == 0U && !forceCheck && !secondaryInterrupterHasPending(iman, passBefore)) {
      res.skipped = true;
      return res;
    }
    if ((iman & kXhciImanIp) != 0U) {
      writeIman(iman);
      ++res.ipClears;
    }
    invokeHandler();
    ++res.passes;
    const uint64_t passAfter = readErdp();
    if (((passBefore ^ passAfter) & kXhciErdpAddrMask) == 0ULL) {
      break;
    }
    ++res.drains;
    passBefore = passAfter;
  }
  res.erdpAfter = passBefore;
  res.progressed = (((res.erdpBefore ^ res.erdpAfter) & kXhciErdpAddrMask) != 0ULL);
  return res;
}

struct MmioIo {
  void *cookie;
  size_t registerBytes;
  int (*read32)(void *cookie, size_t offset, uint32_t *out);
  int (*write32)(void *cookie, size_t offset, uint32_t value);
  int (*barrier)(void *cookie);
};

// Tegra234 Main GPIO & Pinmux helpers (gpio-tegra186.c, pinctrl-tegra234.c).
inline uint32_t tegraGpioCtrlOffset(uint32_t bank, uint32_t port, uint32_t pin) {
  return bank * 0x1000U + port * 0x200U + pin * 0x20U;
}

inline uint32_t tegraGpioSecOffset(uint32_t bank, uint32_t port, uint32_t pin) {
  return bank * 0x1000U + port * 0x40U + pin * 0x08U;
}

inline bool tegraGpioIsAccessible(uint32_t vm, uint32_t scr) {
  if (vm == 0xffffffffU || scr == 0xffffffffU) return false;
  if ((vm & kGpioVmRwMask) != kGpioVmRwMask) return false;
  const bool canRead = ((scr & kGpioScrSecRen) == 0U) || ((scr & kGpioScrSecG1r) != 0U);
  const bool canWrite = ((scr & kGpioScrSecWen) == 0U) || ((scr & kGpioScrSecG1w) != 0U);
  return canRead && canWrite;
}

inline uint32_t planPinmuxGpioOutput(uint32_t curVal) {
  uint32_t v = curVal;
  v &= ~(kPinmuxPmMask | kPinmuxPupdMask | kPinmuxTristateBit |
         kPinmuxEInputBit | kPinmuxLpdrBit | kPinmuxSfioSelBit);
  v |= kPinmuxPmRsvd3 | kPinmuxPupdPullUp;
  return v;
}

struct TegraGpioState {
  bool accessible;
  uint32_t vm;
  uint32_t scr;
  uint32_t enCfg;
  uint32_t outCtrl;
  uint32_t outVal;
  uint32_t input;
};

inline Status readTegraGpioState(const MmioIo &secIo, const MmioIo &gpioIo,
                                 uint32_t bank, uint32_t port, uint32_t pin,
                                 TegraGpioState *out) {
  if (!out || !secIo.read32 || !gpioIo.read32) return Status::BadArgument;
  memset(out, 0, sizeof(*out));
  const size_t secOff = tegraGpioSecOffset(bank, port, pin);
  const size_t ctrlOff = tegraGpioCtrlOffset(bank, port, pin);
  if (secOff + kGpioScrOff + 4U > secIo.registerBytes ||
      ctrlOff + kGpioOutputValueOff + 4U > gpioIo.registerBytes) {
    return Status::OutOfBounds;
  }
  if (secIo.read32(secIo.cookie, secOff + kGpioVmOff, &out->vm) ||
      secIo.read32(secIo.cookie, secOff + kGpioScrOff, &out->scr)) {
    return Status::IoError;
  }
  out->accessible = tegraGpioIsAccessible(out->vm, out->scr);
  if (!out->accessible) return Status::Unsupported;
  if (gpioIo.read32(gpioIo.cookie, ctrlOff + kGpioEnableConfigOff, &out->enCfg) ||
      gpioIo.read32(gpioIo.cookie, ctrlOff + kGpioOutputControlOff, &out->outCtrl) ||
      gpioIo.read32(gpioIo.cookie, ctrlOff + kGpioOutputValueOff, &out->outVal) ||
      gpioIo.read32(gpioIo.cookie, ctrlOff + kGpioInputOff, &out->input)) {
    return Status::IoError;
  }
  return Status::Ok;
}

// Drive a Tegra234 Main GPIO high as an output (tegra186_gpio_direction_output):
// checks VM/SCR access first, sets OUTPUT_VALUE high, clears FLOATED, enables OUT.
inline Status enableTegraGpioOutputHigh(const MmioIo &secIo, const MmioIo &gpioIo,
                                        uint32_t bank, uint32_t port, uint32_t pin,
                                        TegraGpioState *beforeOut, TegraGpioState *afterOut) {
  if (!gpioIo.write32 || !gpioIo.barrier) return Status::BadArgument;
  TegraGpioState before = {};
  const Status st = readTegraGpioState(secIo, gpioIo, bank, port, pin, &before);
  if (beforeOut) *beforeOut = before;
  if (st != Status::Ok) return st;

  const size_t ctrlOff = tegraGpioCtrlOffset(bank, port, pin);
  const uint32_t newVal = before.outVal | kGpioOutputHighBit;
  const uint32_t newCtrl = before.outCtrl & ~kGpioOutputFloatedBit;
  const uint32_t newCfg = before.enCfg | kGpioEnableBit | kGpioOutBit;

  if (gpioIo.write32(gpioIo.cookie, ctrlOff + kGpioOutputValueOff, newVal) ||
      gpioIo.barrier(gpioIo.cookie) ||
      gpioIo.write32(gpioIo.cookie, ctrlOff + kGpioOutputControlOff, newCtrl) ||
      gpioIo.barrier(gpioIo.cookie) ||
      gpioIo.write32(gpioIo.cookie, ctrlOff + kGpioEnableConfigOff, newCfg) ||
      gpioIo.barrier(gpioIo.cookie)) {
    return Status::IoError;
  }

  TegraGpioState after = {};
  const Status rb = readTegraGpioState(secIo, gpioIo, bank, port, pin, &after);
  if (afterOut) *afterOut = after;
  if (rb != Status::Ok) return rb;
  const bool ok = ((after.outVal & kGpioOutputHighBit) != 0U) &&
                  ((after.outCtrl & kGpioOutputFloatedBit) == 0U) &&
                  ((after.enCfg & (kGpioEnableBit | kGpioOutBit)) ==
                   (kGpioEnableBit | kGpioOutBit));
  return ok ? Status::Ok : Status::IoError;
}

// FPCI BAR0/BAR2/CFG1 planner: preserves unrelated bits and skips identical writes.
struct FpciConfigPlan {
  bool writeCfg4;
  uint32_t cfg4Value;
  bool writeCfg7;
  uint32_t cfg7Value;
  bool writeAxiCfg;
  uint32_t axiCfgValue;
  bool writeCfg1;
  uint32_t cfg1Value;
};

inline FpciConfigPlan planFpciConfig(uint32_t curCfg1, uint32_t curCfg4, uint32_t curCfg7,
                                     uint64_t hcdPhys, uint64_t bar2Phys,
                                     uint32_t curAxiCfg = kXusbAxiCfgValue) {
  FpciConfigPlan plan = {};
  plan.cfg4Value = (curCfg4 & ~kXusbBaseAddrMask) | (uint32_t(hcdPhys) & kXusbBaseAddrMask);
  plan.writeCfg4 = (plan.cfg4Value != curCfg4);
  plan.cfg7Value = (curCfg7 & ~kXusbBase2AddrMask) | (uint32_t(bar2Phys) & kXusbBase2AddrMask);
  plan.writeCfg7 = (plan.cfg7Value != curCfg7);
  plan.axiCfgValue = kXusbAxiCfgValue;
  plan.writeAxiCfg = (curAxiCfg != kXusbAxiCfgValue);
  plan.cfg1Value = curCfg1 | kXusbCfg1EnableMask;
  plan.writeCfg1 = (plan.cfg1Value != curCfg1);
  return plan;
}

// BAR2 CSB indirect read (Tegra234 has_bar2 = true; mutates C11_CSBRANGE, so never
// call in read-only probe mode).
inline Status bar2CsbRead32(const MmioIo &bar2, uint32_t csbOffset, uint32_t *out) {
  if (!out || !bar2.read32 || !bar2.write32 || !bar2.barrier) return Status::BadArgument;
  const uint32_t page = (csbOffset >> kCsbPageSelectShift) & kCsbPageSelectMask;
  const uint32_t ofs = csbOffset & kCsbPageOffsetMask;
  const size_t dataOff = kBar2CsbBaseAddr + size_t(ofs);
  if (bar2.registerBytes < kBar2AruC11CsbRange + 4U || dataOff > bar2.registerBytes - 4U) {
    return Status::OutOfBounds;
  }
  if (bar2.write32(bar2.cookie, kBar2AruC11CsbRange, page) || bar2.barrier(bar2.cookie)) {
    return Status::IoError;
  }
  if (bar2.read32(bar2.cookie, dataOff, out)) return Status::IoError;
  return Status::Ok;
}

// Falcon mailbox protocol helpers.
struct MboxMsg {
  uint32_t cmd;
  uint32_t data;
};

inline uint32_t mboxPack(const MboxMsg &msg) {
  return ((msg.cmd & kMboxTypeMask) << kMboxTypeShift) |
         ((msg.data & kMboxDataMask) << kMboxDataShift);
}

inline MboxMsg mboxUnpack(uint32_t raw) {
  MboxMsg msg = {};
  msg.cmd = (raw >> kMboxTypeShift) & kMboxTypeMask;
  msg.data = (raw >> kMboxDataShift) & kMboxDataMask;
  return msg;
}

inline bool mboxRequiresAck(uint32_t cmd) {
  return cmd != kMboxCmdSetBw && cmd != kMboxCmdAck && cmd != kMboxCmdNak;
}

struct MboxAction {
  bool clearOwnerImmediately;
  bool sendReply;
  bool delay500UsBeforeAck;
  bool unknownCmd;
  MboxMsg reply;
};

// Pure Tegra234 mailbox handler matching xhci-tegra.c (tegra234_soc:
// scale_ss_clock = false, 0 HSIC ports, no BPMP dynamic clock scaling wired yet).
inline MboxAction handleMboxCommand(const MboxMsg &msg, uint32_t falconClockKhz) {
  MboxAction act = {};
  act.clearOwnerImmediately = !mboxRequiresAck(msg.cmd);
  switch (msg.cmd) {
    case kMboxCmdIncFalcClock:
    case kMboxCmdDecFalcClock:
      act.sendReply = true;
      act.reply.data = falconClockKhz;
      act.reply.cmd = (falconClockKhz != 0U && falconClockKhz == msg.data) ? kMboxCmdAck : kMboxCmdNak;
      break;
    case kMboxCmdIncSspiClock:
    case kMboxCmdDecSspiClock:
      act.sendReply = true;
      act.reply.cmd = kMboxCmdAck;
      act.reply.data = msg.data;
      break;
    case kMboxCmdSetBw:
    case kMboxCmdAck:
    case kMboxCmdNak:
      break;
    case kMboxCmdSaveDfeCtleCtx:
      act.sendReply = true;
      act.reply.cmd = kMboxCmdAck;
      act.reply.data = msg.data;
      break;
    case kMboxCmdDisableSsLfpsDetection:
      act.sendReply = true;
      act.delay500UsBeforeAck = true;
      act.reply.cmd = kMboxCmdAck;
      act.reply.data = msg.data;
      break;
    case kMboxCmdEnableSsLfpsDetection:
      act.sendReply = true;
      act.reply.cmd = kMboxCmdAck;
      act.reply.data = msg.data;
      break;
    case kMboxCmdStartHsicIdle:
    case kMboxCmdStopHsicIdle:
      act.sendReply = true;
      act.reply.cmd = kMboxCmdNak;
      act.reply.data = msg.data;
      break;
    default:
      act.unknownCmd = true;
      break;
  }
  return act;
}

inline Status mboxSend(const MmioIo &bar2, const MboxMsg &msg, uint32_t maxPolls,
                       void (*delayUs)(void *, uint32_t), void *delayCtx) {
  if (!bar2.read32 || !bar2.write32 || !bar2.barrier ||
      bar2.registerBytes < kBar2AruMboxOwner + 4U) {
    return Status::BadArgument;
  }
  const bool isReply = (msg.cmd == kMboxCmdAck || msg.cmd == kMboxCmdNak);
  uint32_t value = 0;
  if (!isReply) {
    if (bar2.read32(bar2.cookie, kBar2AruMboxOwner, &value)) return Status::IoError;
    if (value != kMboxOwnerNone) return Status::Busy;
    if (bar2.write32(bar2.cookie, kBar2AruMboxOwner, kMboxOwnerSw) || bar2.barrier(bar2.cookie)) {
      return Status::IoError;
    }
    if (bar2.read32(bar2.cookie, kBar2AruMboxOwner, &value)) return Status::IoError;
    if (value != kMboxOwnerSw) return Status::Busy;
  }
  if (bar2.write32(bar2.cookie, kBar2AruMboxDataIn, mboxPack(msg)) || bar2.barrier(bar2.cookie)) {
    return Status::IoError;
  }
  if (bar2.read32(bar2.cookie, kBar2AruMboxCmd, &value)) return Status::IoError;
  value |= kMboxIntEn | kMboxDestFalc;
  if (bar2.write32(bar2.cookie, kBar2AruMboxCmd, value) || bar2.barrier(bar2.cookie)) {
    return Status::IoError;
  }
  if (isReply) return Status::Ok;

  for (uint32_t i = 0; i < maxPolls; ++i) {
    if (bar2.read32(bar2.cookie, kBar2AruMboxOwner, &value)) return Status::IoError;
    if (value == kMboxOwnerNone) return Status::Ok;
    if (delayUs) delayUs(delayCtx, 20U);
  }
  if (bar2.read32(bar2.cookie, kBar2AruMboxOwner, &value)) return Status::IoError;
  return (value == kMboxOwnerNone) ? Status::Ok : Status::Timeout;
}

// XHCI capability / port decoders.
struct XhciCapInfo {
  bool sane;
  uint8_t capLength;
  uint16_t hciVersion;
  uint32_t hcsParams1;
  uint32_t hcsParams2;
  uint32_t hcsParams3;
  uint32_t hccParams1;
  uint32_t hccParams2;
  uint32_t maxSlots;
  uint32_t maxIntrs;
  uint32_t maxPorts;
  uint32_t ac64;
  uint32_t csz;
  uint32_t ppc;
};

inline bool isCapHeaderSane(uint32_t capBase, uint32_t hcsParams1) {
  const uint32_t capLen = capBase & 0xffU;
  const uint32_t maxSlots = hcsParams1 & 0xffU;
  const uint32_t maxPorts = (hcsParams1 >> 24) & 0xffU;
  if (capBase == 0xffffffffU || hcsParams1 == 0xffffffffU || hcsParams1 == 0U) return false;
  if (capLen < 0x20U || capLen >= 0x100U || (capLen & 3U) != 0U) return false;
  if (maxSlots == 0U || maxPorts == 0U) return false;
  return true;
}

inline XhciCapInfo decodeCapRegs(uint32_t capBase, uint32_t hcs1, uint32_t hcs2,
                                 uint32_t hcs3, uint32_t hcc1, uint32_t hcc2) {
  XhciCapInfo info = {};
  info.sane = isCapHeaderSane(capBase, hcs1);
  info.capLength = uint8_t(capBase & 0xffU);
  info.hciVersion = uint16_t((capBase >> 16) & 0xffffU);
  info.hcsParams1 = hcs1;
  info.hcsParams2 = hcs2;
  info.hcsParams3 = hcs3;
  info.hccParams1 = hcc1;
  info.hccParams2 = hcc2;
  info.maxSlots = hcs1 & 0xffU;
  info.maxIntrs = (hcs1 >> 8) & 0x7ffU;
  info.maxPorts = (hcs1 >> 24) & 0xffU;
  info.ac64 = hcc1 & 1U;
  info.csz = (hcc1 >> 2) & 1U;
  info.ppc = (hcc1 >> 3) & 1U;
  return info;
}

inline uint32_t portSpeedCode(uint32_t portsc) {
  return (portsc >> kXhciPortScSpeedShift) & kXhciPortScSpeedMask;
}

inline const char *portSpeedName(uint32_t speedCode) {
  switch (speedCode) {
    case 1: return "FS";
    case 2: return "LS";
    case 3: return "HS";
    case 4: return "SS";
    case 5: return "SS+";
    default: return "none";
  }
}

struct XhciSnapshot {
  XhciCapInfo cap;
  uint32_t usbCmd;
  uint32_t usbSts;
  uint32_t pageSize;
  uint32_t loggedPorts;
  uint32_t portSc[kXhciMaxLogPorts];
};

// Strictly read-only XHCI snapshot.
inline Status readXhciSnapshot(const MmioIo &hcd, XhciSnapshot *out) {
  if (!out || !hcd.read32 || hcd.registerBytes < 0x20U) return Status::BadArgument;
  memset(out, 0, sizeof(*out));
  uint32_t capBase = 0, hcs1 = 0, hcs2 = 0, hcs3 = 0, hcc1 = 0, hcc2 = 0;
  if (hcd.read32(hcd.cookie, kXhciCapLength, &capBase) ||
      hcd.read32(hcd.cookie, kXhciHcsParams1, &hcs1) ||
      hcd.read32(hcd.cookie, kXhciHcsParams2, &hcs2) ||
      hcd.read32(hcd.cookie, kXhciHcsParams3, &hcs3) ||
      hcd.read32(hcd.cookie, kXhciHccParams1, &hcc1) ||
      hcd.read32(hcd.cookie, kXhciHccParams2, &hcc2)) {
    return Status::IoError;
  }
  out->cap = decodeCapRegs(capBase, hcs1, hcs2, hcs3, hcc1, hcc2);
  if (!out->cap.sane) return Status::Unsupported;
  const size_t opBase = out->cap.capLength;
  if (opBase + kXhciOpPageSize + 4U > hcd.registerBytes) return Status::OutOfBounds;
  if (hcd.read32(hcd.cookie, opBase + kXhciOpUsbCmd, &out->usbCmd) ||
      hcd.read32(hcd.cookie, opBase + kXhciOpUsbSts, &out->usbSts) ||
      hcd.read32(hcd.cookie, opBase + kXhciOpPageSize, &out->pageSize)) {
    return Status::IoError;
  }
  const uint32_t limit =
      out->cap.maxPorts < kXhciMaxLogPorts ? out->cap.maxPorts : kXhciMaxLogPorts;
  for (uint32_t i = 0; i < limit; ++i) {
    const size_t off = opBase + kXhciOpPortScBase + size_t(i) * 0x10U;
    if (off + 4U > hcd.registerBytes) break;
    if (hcd.read32(hcd.cookie, off, &out->portSc[i])) return Status::IoError;
    ++out->loggedPorts;
  }
  return Status::Ok;
}

// Strictly read-only padctl + AO snapshot.
struct PadctlSnapshot {
  uint32_t usb2PadMux;
  uint32_t usb2PortCap;
  uint32_t ssPortCap;
  uint32_t usb2OcMap;
  uint32_t vbusOcMap;
  uint32_t ocDet;
  uint32_t elpgProgram;
  uint32_t elpgProgram1;
  uint32_t ssPortCfg;
  uint32_t biasCtl0;
  uint32_t biasCtl1;
  uint32_t biasCtl2;
  uint32_t vbusId;
  uint32_t batChrgCtl1[kPadctlPortCount];
  uint32_t otgCtl0[kPadctlPortCount];
  uint32_t otgCtl1[kPadctlPortCount];
  uint32_t otgCtl3[kPadctlPortCount];
  uint32_t aoSavedState[kPadctlPortCount];
  uint32_t aoPadCfg[kPadctlPortCount];
  bool aoValid;
};

inline Status readPadctlSnapshot(const MmioIo &padctl, const MmioIo &ao, PadctlSnapshot *out) {
  if (!out || !padctl.read32 || padctl.registerBytes < kPadctlUsb2VbusId + 4U) {
    return Status::BadArgument;
  }
  memset(out, 0, sizeof(*out));
  if (padctl.read32(padctl.cookie, kPadctlUsb2PadMux, &out->usb2PadMux) ||
      padctl.read32(padctl.cookie, kPadctlUsb2PortCap, &out->usb2PortCap) ||
      padctl.read32(padctl.cookie, kPadctlSsPortCap, &out->ssPortCap) ||
      padctl.read32(padctl.cookie, kPadctlUsb2OcMap, &out->usb2OcMap) ||
      padctl.read32(padctl.cookie, kPadctlVbusOcMap, &out->vbusOcMap) ||
      padctl.read32(padctl.cookie, kPadctlOcDet, &out->ocDet) ||
      padctl.read32(padctl.cookie, kPadctlElpgProgram, &out->elpgProgram) ||
      padctl.read32(padctl.cookie, kPadctlElpgProgram1, &out->elpgProgram1) ||
      padctl.read32(padctl.cookie, kPadctlSsPortCfg, &out->ssPortCfg) ||
      padctl.read32(padctl.cookie, kPadctlUsb2BiasCtl0, &out->biasCtl0) ||
      padctl.read32(padctl.cookie, kPadctlUsb2BiasCtl1, &out->biasCtl1) ||
      padctl.read32(padctl.cookie, kPadctlUsb2BiasCtl2, &out->biasCtl2) ||
      padctl.read32(padctl.cookie, kPadctlUsb2VbusId, &out->vbusId)) {
    return Status::IoError;
  }
  for (uint32_t i = 0; i < kPadctlPortCount; ++i) {
    if (padctl.read32(padctl.cookie, padctlUsb2BatChrgOtgCtl1(i), &out->batChrgCtl1[i]) ||
        padctl.read32(padctl.cookie, padctlUsb2OtgCtl0(i), &out->otgCtl0[i]) ||
        padctl.read32(padctl.cookie, padctlUsb2OtgCtl1(i), &out->otgCtl1[i]) ||
        padctl.read32(padctl.cookie, padctlUsb2OtgCtl3(i), &out->otgCtl3[i])) {
      return Status::IoError;
    }
  }
  if (ao.read32 && ao.registerBytes >= padctlAoUtmipPadCfg(kPadctlPortCount - 1U) + 4U) {
    out->aoValid = true;
    for (uint32_t i = 0; i < kPadctlPortCount; ++i) {
      if (ao.read32(ao.cookie, padctlAoUtmipSavedState(i), &out->aoSavedState[i]) ||
          ao.read32(ao.cookie, padctlAoUtmipPadCfg(i), &out->aoPadCfg[i])) {
        return Status::IoError;
      }
    }
  }
  return Status::Ok;
}

inline bool isUsb2PortHost(const PadctlSnapshot &snap, uint32_t portIdx) {
  if (portIdx >= kPadctlPortCount) return false;
  const uint32_t mux = (snap.usb2PadMux >> (portIdx * 2U)) & 3U;
  const uint32_t cap = (snap.usb2PortCap >> (portIdx * 4U)) & 3U;
  return mux == kPadctlUsb2MuxXusb && cap == kPadctlPortCapHost;
}

// Pure host-lane padctl planner for p3737-0000+p3701 (never touches OTG usb2-0 / usb3-1).
struct PadctlHostPlan {
  uint32_t usb2PadMux;
  uint32_t usb2PortCap;
  uint32_t ssPortCap;
  bool writeMux;
  bool writeU2Cap;
  bool writeSsCap;
  bool powerOnBias;
  uint32_t powerOnU2Mask;
  uint32_t powerOnVregMask;
  uint32_t unclampSsMask;
};

inline PadctlHostPlan planPadctlHostInit(const PadctlSnapshot &snap,
                                         uint32_t hostUsb2Mask = kOrinHostUsb2Mask,
                                         uint32_t hostSsMask = kOrinHostUsb3Mask) {
  PadctlHostPlan plan = {};
  plan.usb2PadMux = snap.usb2PadMux;
  plan.usb2PortCap = snap.usb2PortCap;
  plan.ssPortCap = snap.ssPortCap;
  for (uint32_t i = 0; i < kPadctlPortCount; ++i) {
    if (hostUsb2Mask & (1U << i)) {
      plan.usb2PadMux = (plan.usb2PadMux & ~(3U << (i * 2U))) | (kPadctlUsb2MuxXusb << (i * 2U));
      plan.usb2PortCap = (plan.usb2PortCap & ~(3U << (i * 4U))) | (kPadctlPortCapHost << (i * 4U));
      if ((snap.otgCtl0[i] & (kPadctlUsb2OtgPd | kPadctlUsb2OtgPdZi)) != 0U ||
          (snap.otgCtl0[i] & kPadctlUsb2OtgTermSel) == 0U ||
          (snap.otgCtl1[i] & kPadctlUsb2OtgPdDr) != 0U) {
        plan.powerOnU2Mask |= (1U << i);
      }
      if ((snap.batChrgCtl1[i] & kPadctlBatChrgPdVreg) != 0U) {
        plan.powerOnVregMask |= (1U << i);
      }
    }
    if (hostSsMask & (1U << i)) {
      plan.ssPortCap = (plan.ssPortCap & ~(3U << (i * 4U))) | (kPadctlPortCapHost << (i * 4U));
      const uint32_t clampBits = padctlSsElpgVcoreDown(i) | padctlSsElpgClampEnEarly(i) |
                                 padctlSsElpgClampEn(i);
      if ((snap.elpgProgram1 & clampBits) != 0U) {
        plan.unclampSsMask |= (1U << i);
      }
    }
  }
  plan.writeMux = (plan.usb2PadMux != snap.usb2PadMux);
  plan.writeU2Cap = (plan.usb2PortCap != snap.usb2PortCap);
  plan.writeSsCap = (plan.ssPortCap != snap.ssPortCap);
  plan.powerOnBias = (plan.powerOnU2Mask != 0U) && ((snap.biasCtl0 & kPadctlBiasPadPd) != 0U);
  return plan;
}

// Tegra234 SMMU-500 (smmu_niso1 @ 0x08000000) stream inspection and bypass helper.
// Follows TegraNvmeCore.h EXIDVALID sequencing + dsb sy + readback verification.
// Never touches global sCR0 or unrelated stream entries (e.g., RTL8125 SID 0x05).
enum class SmmuStreamAction : uint32_t {
  GlobalBypass = 0,
  MatchedBypass,
  UnmatchedBypass,
  NeedsTranslation,
  MatchedFault,
  UnmatchedFault,
  ConflictAmbiguous,
  FaultPending,
  IoError,
  Unsupported,
};

struct SmmuStreamReport {
  SmmuStreamAction action;
  uint32_t idr0;
  uint32_t scr0;
  uint32_t gfsr;
  uint32_t numSmrg;
  uint32_t exids;
  uint32_t matchCount;
  uint32_t matchedSlot;
  uint32_t firstFreeSlot;
  uint32_t contextBank;
  uint32_t smr;
  uint32_t s2cr;
  bool hasFreeSlot;
};

inline bool smmuExidsActive(uint32_t idr0, uint32_t scr0) {
  return (idr0 & kSmmuIdr0Exids) != 0U && (scr0 & kSmmuScr0ExidEnable) != 0U;
}

inline bool smmuSlotValid(uint32_t idr0, uint32_t scr0, uint32_t smr, uint32_t s2cr) {
  return smmuExidsActive(idr0, scr0) ? ((s2cr & kSmmuS2crExidValid) != 0U)
                                     : ((smr & kSmmuSmrValid) != 0U);
}

inline uint32_t smmuSidMask(uint32_t idr0, uint32_t scr0) {
  if (smmuExidsActive(idr0, scr0)) return 0xffffU;
  const uint32_t bits = (idr0 >> 9) & 0xfU;
  return (bits >= 16U) ? 0xffffU : ((1U << bits) - 1U);
}

inline bool smmuSmrMatches(uint32_t idr0, uint32_t scr0, uint32_t smr, uint16_t streamId) {
  const uint32_t sidMask = smmuSidMask(idr0, scr0);
  const uint32_t id = smr & 0xffffU;
  const uint32_t mask = (smr >> 16) & (smmuExidsActive(idr0, scr0) ? 0xffffU : 0x7fffU);
  return ((uint32_t(streamId) ^ id) & ~mask & sidMask) == 0U;
}

inline SmmuStreamReport inspectSmmuStream(const MmioIo &io, uint16_t streamId) {
  SmmuStreamReport rep = {};
  rep.action = SmmuStreamAction::Unsupported;
  if (!io.read32 || io.registerBytes < kSmmuS2crBase + 4U) return rep;
  if (io.read32(io.cookie, kSmmuIdr0, &rep.idr0) ||
      io.read32(io.cookie, kSmmuScr0, &rep.scr0) ||
      io.read32(io.cookie, kSmmuGfsr, &rep.gfsr)) {
    rep.action = SmmuStreamAction::IoError;
    return rep;
  }
  rep.numSmrg = rep.idr0 & 0xffU;
  rep.exids = smmuExidsActive(rep.idr0, rep.scr0) ? 1U : 0U;
  if (rep.scr0 & kSmmuScr0ClientPd) {
    rep.action = SmmuStreamAction::GlobalBypass;
    return rep;
  }
  if (!(rep.idr0 & kSmmuIdr0Sms) || rep.numSmrg == 0U ||
      kSmmuS2crBase + size_t(rep.numSmrg) * 4U > io.registerBytes) {
    rep.action = SmmuStreamAction::Unsupported;
    return rep;
  }
  if (rep.gfsr != 0U) {
    rep.action = SmmuStreamAction::FaultPending;
    return rep;
  }
  const uint32_t sidMask = smmuSidMask(rep.idr0, rep.scr0);
  if ((uint32_t(streamId) & ~sidMask) != 0U) {
    rep.action = SmmuStreamAction::Unsupported;
    return rep;
  }
  for (uint32_t slot = 0; slot < rep.numSmrg; ++slot) {
    uint32_t smr = 0, s2cr = 0;
    if (io.read32(io.cookie, kSmmuSmrBase + size_t(slot) * 4U, &smr) ||
        io.read32(io.cookie, kSmmuS2crBase + size_t(slot) * 4U, &s2cr)) {
      rep.action = SmmuStreamAction::IoError;
      return rep;
    }
    if (!smmuSlotValid(rep.idr0, rep.scr0, smr, s2cr)) {
      if (!rep.hasFreeSlot) {
        rep.hasFreeSlot = true;
        rep.firstFreeSlot = slot;
      }
      continue;
    }
    if (smmuSmrMatches(rep.idr0, rep.scr0, smr, streamId)) {
      if (rep.matchCount == 0U) {
        rep.matchedSlot = slot;
        rep.smr = smr;
        rep.s2cr = s2cr;
        rep.contextBank = s2cr & 0xffU;
      }
      ++rep.matchCount;
    }
  }
  if (rep.matchCount > 1U) {
    rep.action = SmmuStreamAction::ConflictAmbiguous;
    return rep;
  }
  if (rep.matchCount == 0U) {
    rep.action = (rep.scr0 & kSmmuScr0Usfcfg) ? SmmuStreamAction::UnmatchedFault
                                              : SmmuStreamAction::UnmatchedBypass;
    return rep;
  }
  const uint32_t type = rep.s2cr & kSmmuS2crTypeMask;
  if (type == kSmmuS2crTypeBypass) {
    rep.action = SmmuStreamAction::MatchedBypass;
  } else if (type == kSmmuS2crTypeTrans) {
    rep.action = SmmuStreamAction::NeedsTranslation;
  } else {
    rep.action = SmmuStreamAction::MatchedFault;
  }
  return rep;
}

inline Status configureSmmuStreamBypass(const MmioIo &io, uint16_t streamId,
                                        SmmuStreamReport *out, uint32_t maxAttempts = 4U) {
  if (!out || !io.write32 || !io.barrier || maxAttempts == 0U) return Status::BadArgument;
  for (uint32_t attempt = 0; attempt < maxAttempts; ++attempt) {
    *out = inspectSmmuStream(io, streamId);
    if (out->action == SmmuStreamAction::GlobalBypass ||
        out->action == SmmuStreamAction::MatchedBypass) {
      return Status::Ok;
    }
    if (out->action == SmmuStreamAction::ConflictAmbiguous ||
        out->action == SmmuStreamAction::FaultPending ||
        out->action == SmmuStreamAction::IoError ||
        out->action == SmmuStreamAction::Unsupported) {
      return Status::Unsupported;
    }
    if (out->matchCount == 1U) {
      const uint32_t mask = (out->smr >> 16) & (out->exids ? 0xffffU : 0x7fffU);
      if ((mask & smmuSidMask(out->idr0, out->scr0)) != 0U) return Status::Ambiguous;
    }
    const uint32_t slot = (out->matchCount == 1U) ? out->matchedSlot : out->firstFreeSlot;
    if (out->matchCount == 0U && !out->hasFreeSlot) return Status::OutOfBounds;

    const size_t smrOff = kSmmuSmrBase + size_t(slot) * 4U;
    const size_t s2crOff = kSmmuS2crBase + size_t(slot) * 4U;
    const uint32_t desiredSmr = (out->exids ? 0U : kSmmuSmrValid) | uint32_t(streamId);
    const uint32_t desiredS2cr = kSmmuS2crTypeBypass | (out->exids ? kSmmuS2crExidValid : 0U);

    if (io.write32(io.cookie, s2crOff, kSmmuS2crTypeBypass) || io.barrier(io.cookie)) {
      return Status::IoError;
    }
    if (io.write32(io.cookie, smrOff, desiredSmr) || io.barrier(io.cookie)) {
      return Status::IoError;
    }
    if (out->exids) {
      if (io.write32(io.cookie, s2crOff, desiredS2cr) || io.barrier(io.cookie)) {
        return Status::IoError;
      }
    }
    uint32_t rbSmr = 0, rbS2cr = 0;
    if (io.read32(io.cookie, smrOff, &rbSmr) || io.read32(io.cookie, s2crOff, &rbS2cr)) {
      return Status::IoError;
    }
    if (rbSmr == desiredSmr && rbS2cr == desiredS2cr) {
      *out = inspectSmmuStream(io, streamId);
      return (out->action == SmmuStreamAction::MatchedBypass) ? Status::Ok : Status::Unsupported;
    }
    // Retry on free-slot collision with a concurrent stream (e.g., RTL8125 SID 0x05).
  }
  return Status::Busy;
}

} // namespace orin_usb
