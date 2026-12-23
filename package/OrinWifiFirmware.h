// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Phase 2 skeleton: Realtek RTL8852BE firmware staging contract and RTW89 MFW
// (multi-firmware container) header validator for Jetson AGX Orin 64G.
//
// Mirrors UniXNU-sheng/package/WifiFirmware.h path conventions and Linux
// drivers/net/wireless/realtek/rtw89/fw.h (struct rtw89_mfw_hdr / rtw89_mfw_info).
// Verified against live Orin /lib/firmware/rtw89/rtw8852b_fw-1.bin (v0.29.29.5).
//
// Freestanding C++17 (no STL/exceptions/RTTI) for XNU kernel + host unit tests.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define ORIN_WIFI_FIRMWARE_PREFIX "firmware/rtw89"
#define ORIN_WIFI_FIRMWARE_ROOT "/private/var/ngpu/" ORIN_WIFI_FIRMWARE_PREFIX
#define ORIN_WIFI_FW_PRIMARY "rtw8852b_fw-1.bin"
#define ORIN_WIFI_FW_FALLBACK "rtw8852b_fw.bin"

namespace orin_wifi_rtw89 {

static constexpr uint8_t kRtw89MfwSig = 0xffU;
static constexpr size_t kRtw89MfwHdrBytes = 16U;
static constexpr size_t kRtw89MfwInfoBytes = 16U;
static constexpr size_t kOrinWifiMaxFwBytes = 4U * 1024U * 1024U; // 4 MiB safety cap

// Subset of Linux rtw89_fw_type values used by rtw8852b_fw-1.bin.
enum class Rtw89FwType : uint8_t {
  Normal = 1,
  Wowlan = 3,
  NormalCe = 5,
  BbMcu0 = 6,
  BbMcu1 = 7,
};

struct Rtw89MfwVersion {
  uint8_t major;
  uint8_t minor;
  uint8_t sub;
  uint8_t idx;
};

struct Rtw89MfwSlice {
  uint8_t cv;
  uint8_t type;
  uint8_t mp;
  uint32_t offset;
  uint32_t size;
  Rtw89MfwVersion version;
};

inline uint32_t loadLe32(const uint8_t *p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
         (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

// Reject path traversal or unexpected characters before opening under ORIN_WIFI_FIRMWARE_ROOT.
inline bool isSafeFirmwareName(const char *name) {
  if (!name || !name[0]) return false;
  size_t len = 0;
  for (const char *p = name; *p; ++p, ++len) {
    if (len >= 64U) return false;
    const char c = *p;
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    if (!ok) return false;
    if (c == '.' && p[1] == '.') return false;
  }
  return name[0] != '.';
}

// Parse an RTW89 MFW container header and select the sub-firmware matching
// (chipCut, wantedType). Validates every slice bound against totalSize.
inline bool selectMfwImage(const uint8_t *buf, size_t totalSize,
                           uint8_t chipCut, Rtw89FwType wantedType,
                           Rtw89MfwSlice *out) {
  if (!buf || !out || totalSize < kRtw89MfwHdrBytes || totalSize > kOrinWifiMaxFwBytes) {
    return false;
  }
  if (buf[0] != kRtw89MfwSig) return false;
  const uint8_t fwNr = buf[1];
  if (fwNr == 0U || fwNr > 32U) return false;
  const size_t tableEnd = kRtw89MfwHdrBytes + size_t(fwNr) * kRtw89MfwInfoBytes;
  if (tableEnd > totalSize) return false;

  const Rtw89MfwVersion ver = {buf[4], buf[5], buf[6], buf[7]};
  for (uint8_t i = 0; i < fwNr; ++i) {
    const uint8_t *ent = buf + kRtw89MfwHdrBytes + size_t(i) * kRtw89MfwInfoBytes;
    const uint8_t cv = ent[0];
    const uint8_t type = ent[1];
    const uint8_t mp = ent[2];
    const uint32_t shift = loadLe32(ent + 4);
    const uint32_t sz = loadLe32(ent + 8);
    if (cv == chipCut && type == static_cast<uint8_t>(wantedType) && mp == 0U) {
      if (sz == 0U || shift < tableEnd || size_t(shift) > totalSize ||
          size_t(sz) > totalSize - size_t(shift)) {
        return false;
      }
      out->cv = cv;
      out->type = type;
      out->mp = mp;
      out->offset = shift;
      out->size = sz;
      out->version = ver;
      return true;
    }
  }
  return false;
}

} // namespace orin_wifi_rtw89
