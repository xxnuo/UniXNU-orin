// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Phase 2 skeleton: Host-testable Linux KPI delta helpers required to compile
// unmodified Linux rtw89 (rtw89_core + rtw89_pci + rtw89_8852b + rtw89_8852be)
// on top of UniXNU/Ath12kWifi's existing shim/ + mac80211 + cfg80211 runtime.
//
// Audited against arm64 rtw89_{core,pci,8852b,8852be}.ko (177 external symbols):
//   - 47 mac80211/cfg80211 APIs -> already provided by Ath12kWifi
//   - 65 kernel/DMA/PCI/skb/workqueue helpers -> already in Ath12kWifi/shim
//   - 22 debugfs/trace/fortify/compiler internals -> disabled/inlined in shim
//   - Genuine new KPI delta: linux/iopoll.h, linux/ip.h, linux/udp.h,
//     memchr_inv, pci_find_ext_capability, devm_request_threaded_irq, and
//     BAR2 + single-MSI vector wiring in nw_pci.c.
//
// Freestanding C++17 (no STL/exceptions/RTTI) for XNU kernel + host unit tests.

#include <stddef.h>
#include <stdint.h>

namespace orin_wifi_rtw89 {

// Equivalent to Linux lib/string.c memchr_inv(): find first byte != c.
inline const void *memchrInv(const void *start, uint8_t c, size_t bytes) {
  const auto *p = static_cast<const uint8_t *>(start);
  for (size_t i = 0; i < bytes; ++i) {
    if (p[i] != c) return p + i;
  }
  return nullptr;
}

// PCIe Extended Capability IDs queried by Linux rtw89/pci.c.
static constexpr uint16_t kPcieExtCapIdAer = 0x0001U;
static constexpr uint16_t kPcieExtCapIdDsn = 0x0003U;
static constexpr uint16_t kPcieExtCapIdLtr = 0x0018U;
static constexpr uint16_t kPcieExtCapIdL1ss = 0x001eU;
static constexpr uint16_t kPcieExtCapBase = 0x100U;
static constexpr uint16_t kPcieExtCapLimit = 0xffcU;

// Walk PCIe Extended Capability list (0x100..0xffc) via 32-bit config reads.
// Equivalent to Linux pci_find_ext_capability(). Returns offset or 0 if absent.
using PciCfgRead32Fn = int (*)(void *cookie, uint16_t offset, uint32_t *out);

inline uint16_t findPcieExtCapability(void *cookie, PciCfgRead32Fn read32, uint16_t wantId) {
  if (!read32 || wantId == 0U) return 0U;
  uint16_t pos = kPcieExtCapBase;
  // Cap at 48 hops to guarantee termination even on corrupt hardware lists.
  for (unsigned hop = 0; hop < 48U && pos >= kPcieExtCapBase && pos <= kPcieExtCapLimit; ++hop) {
    if ((pos & 3U) != 0U) return 0U;
    uint32_t hdr = 0U;
    if (read32(cookie, pos, &hdr) != 0 || hdr == 0U || hdr == 0xffffffffU) return 0U;
    const uint16_t id = static_cast<uint16_t>(hdr & 0xffffU);
    if (id == wantId) return pos;
    const uint16_t next = static_cast<uint16_t>((hdr >> 20) & 0xffcU);
    if (next == 0U || next == pos) return 0U;
    pos = next;
  }
  return 0U;
}

// Generic register poll helper backing linux/iopoll.h read_poll_timeout_atomic().
using PollRead32Fn = uint32_t (*)(void *cookie, uint32_t offset);
using PollCond32Fn = bool (*)(uint32_t val);
using PollDelayUsFn = void (*)(void *cookie, uint32_t us);

inline int pollReg32Timeout(void *cookie, PollRead32Fn read32, uint32_t offset,
                            PollCond32Fn cond, uint32_t sleepUs, uint32_t timeoutUs,
                            PollDelayUsFn delayUs, uint32_t *lastVal) {
  if (!read32 || !cond) return -22; // -EINVAL
  uint32_t elapsed = 0U;
  for (;;) {
    const uint32_t val = read32(cookie, offset);
    if (lastVal) *lastVal = val;
    if (cond(val)) return 0;
    if (elapsed >= timeoutUs) return -110; // -ETIMEDOUT
    const uint32_t step = (sleepUs > 0U) ? sleepUs : 1U;
    if (delayUs) delayUs(cookie, step);
    elapsed += step;
  }
}

// Compact Linux iphdr / udphdr layout check for rtw89/coex.c packet inspection.
struct LinuxIpHdr {
  uint8_t ihl_ver;
  uint8_t tos;
  uint16_t tot_len;
  uint16_t id;
  uint16_t frag_off;
  uint8_t ttl;
  uint8_t protocol;
  uint16_t check;
  uint32_t saddr;
  uint32_t daddr;
};
struct LinuxUdpHdr {
  uint16_t source;
  uint16_t dest;
  uint16_t len;
  uint16_t check;
};
static_assert(sizeof(LinuxIpHdr) == 20, "struct iphdr must be 20 bytes");
static_assert(sizeof(LinuxUdpHdr) == 8, "struct udphdr must be 8 bytes");

// Board descriptor for Phase 2 Rtw89Wifi -> nw_pci.c binding (single-MSI, BAR2).
struct OrinWifiBoardConfig {
  uint16_t vendorId;
  uint16_t deviceId;
  uint16_t subsysVendorId;
  uint16_t subsysDeviceId;
  uint8_t barIndex;
  uint8_t msiCapOffset;
  uint8_t msiVectors;
  uint8_t reserved;
  uint32_t gicIntrSpi;
  uint32_t gicMsiSpi;
  uint64_t barCpuPhys;
  uint64_t barSize;
};

inline OrinWifiBoardConfig defaultOrinRtl8852beBoardConfig() {
  OrinWifiBoardConfig cfg = {};
  cfg.vendorId = 0x10ecU;
  cfg.deviceId = 0xb852U;
  cfg.subsysVendorId = 0x1a3bU;
  cfg.subsysDeviceId = 0x5470U;
  cfg.barIndex = 2U;
  cfg.msiCapOffset = 0x50U;
  cfg.msiVectors = 1U;
  cfg.gicIntrSpi = 53U;
  cfg.gicMsiSpi = 54U;
  cfg.barCpuPhys = 0x2b28000000ULL;
  cfg.barSize = 0x100000ULL;
  return cfg;
}

} // namespace orin_wifi_rtw89
