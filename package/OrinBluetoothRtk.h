// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Host-testable Realtek RTL8852BE USB Bluetooth 5.2 (13d3:3570) protocol core:
//   - Linux btrtl.c / btusb.c epatch v1 firmware parser & 0xfc20 fragment downloader
//   - USB HCI Interrupt-IN (0x81) / Bulk-IN (0x82) -> H4 reassemblers
//   - H4 (/dev/cu.BLTH, UniXNU/QcaBluetooth qbt_tty.c contract) -> USB EP0/EP2 parser
//
// No STL, exceptions, or RTTI so this header compiles identically under XNU
// kernel clang (-mgeneral-regs-only) and host clang++/g++ -std=c++17 -Werror.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace orin_bt {

// Verified live Jetson AGX Orin M.2 Key-E Realtek RTL8852BE USB Bluetooth radio
// (lsusb -d 13d3:3570 -v, Linux btusb.c + btrtl.c).
static constexpr uint16_t kRtkBtVidImc = 0x13d3U;
static constexpr uint16_t kRtkBtPidOrin8852be = 0x3570U;
static constexpr uint16_t kRtkBtVidRealtek = 0x0bdaU;

static constexpr uint8_t kUsbClassWireless = 0xe0U;
static constexpr uint8_t kUsbSubClassRf = 0x01U;
static constexpr uint8_t kUsbProtoBluetooth = 0x01U;

// Interface 0 endpoints (verified from live lsusb -v on Orin).
static constexpr uint8_t kUsbEpEvtIn = 0x81U;  // Interrupt IN, wMaxPacketSize=16
static constexpr uint8_t kUsbEpAclOut = 0x02U; // Bulk OUT, wMaxPacketSize=64
static constexpr uint8_t kUsbEpAclIn = 0x82U;  // Bulk IN, wMaxPacketSize=64

// USB Class Request for HCI Command over EP0 Control OUT (BT Core Spec Vol 4 Part B).
static constexpr uint8_t kUsbReqTypeHciCmd = 0x20U; // Host-to-device | Class | Device
static constexpr uint8_t kUsbReqHciCmd = 0x00U;

// HCI H4 packet indicator bytes (BT Core Spec Vol 4 Part A).
enum H4Type : uint8_t {
  kH4Cmd = 0x01U,
  kH4Acl = 0x02U,
  kH4Sco = 0x03U,
  kH4Evt = 0x04U,
};

// Standard & Realtek Vendor-Specific HCI opcodes (Linux btrtl.c / btrtl.h).
static constexpr uint16_t kHciOpReset = 0x0c03U;
static constexpr uint16_t kHciOpReadLocalVersion = 0x1001U;
static constexpr uint16_t kHciOpReadBdAddr = 0x1009U;
static constexpr uint16_t kRtlOpDownload = 0xfc20U;
static constexpr uint16_t kRtlOpReadReg16 = 0xfc61U;
static constexpr uint16_t kRtlOpDropFw = 0xfc66U;
static constexpr uint16_t kRtlOpReadRomVersion = 0xfc6dU;

static constexpr uint8_t kHciEvtCommandComplete = 0x0eU;
static constexpr uint8_t kHciEvtCommandStatus = 0x0fU;

// Realtek RTL8852B identifiers (Linux btrtl.c).
static constexpr uint16_t kRtlRomLmp8852a = 0x8852U;
static constexpr uint16_t kRtlHciRev8852b = 0x000bU;
static constexpr uint8_t kRtlHciVer52 = 0x0bU;
static constexpr uint8_t kRtlProjectId8852b = 20U;
static constexpr uint32_t kRtlFragLen = 252U;
static constexpr uint32_t kRtlConfigMagic = 0x8723ab55U;

static constexpr size_t kHciMaxCmdBytes = 3U + 255U;   // 258 B
static constexpr size_t kHciMaxEvtBytes = 2U + 255U;   // 257 B
static constexpr size_t kHciMaxAclBytes = 4U + 1024U;  // 1028 B (RTL8852BE ACL MTU 1021)
static constexpr size_t kHciMaxScoBytes = 3U + 255U;   // 258 B

// Vendor 0xfc61 register read parameters (Linux btrtl.c).
static constexpr uint8_t kRtlParamChipSubver[5] = {0x10U, 0x38U, 0x04U, 0x28U, 0x80U};
static constexpr uint8_t kRtlParamSecProj[5] = {0x10U, 0xa4U, 0xadU, 0x00U, 0xb0U};

enum class Status : uint32_t {
  Ok = 0,
  BadArgument,
  BadFormat,
  UnsupportedChip,
  NotFound,
  BufferTooSmall,
  DeviceError,
  Timeout,
  IoError,
};

inline uint16_t readLe16(const uint8_t *p) {
  return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}

inline uint32_t readLe32(const uint8_t *p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
         (uint32_t(p[3]) << 24);
}

inline void writeLe16(uint8_t *p, uint16_t v) {
  p[0] = uint8_t(v & 0xffU);
  p[1] = uint8_t((v >> 8) & 0xffU);
}

inline void writeLe32(uint8_t *p, uint32_t v) {
  p[0] = uint8_t(v & 0xffU);
  p[1] = uint8_t((v >> 8) & 0xffU);
  p[2] = uint8_t((v >> 16) & 0xffU);
  p[3] = uint8_t((v >> 24) & 0xffU);
}

// Check if USB VID/PID is a known RTL8852BE Bluetooth controller (btusb.c).
inline bool isRtl8852beUsbDevice(uint16_t vid, uint16_t pid) {
  if (vid == kRtkBtVidImc) {
    return pid == 0x3570U || pid == 0x3571U || pid == 0x3572U || pid == 0x3591U;
  }
  if (vid == kRtkBtVidRealtek) {
    return pid == 0x4853U || pid == 0x887bU || pid == 0xb85bU;
  }
  return false;
}

// Realtek epatch v1 ("Realtech") parsed metadata (Linux btrtl.c:rtlbt_parse_firmware).
struct RtlEpatchInfo {
  uint32_t fwVersion;
  uint16_t numPatches;
  uint16_t matchedChipId;
  uint32_t patchOffset;
  uint16_t patchLength;
  uint8_t projectId;
};

inline Status parseRtlEpatchV1(const uint8_t *fw, size_t fwLen, uint8_t romVersion,
                               uint8_t expectedProjectId, RtlEpatchInfo *out) {
  static constexpr uint8_t kSig[8] = {'R', 'e', 'a', 'l', 't', 'e', 'c', 'h'};
  static constexpr uint8_t kExtSig[4] = {0x51U, 0x04U, 0xfdU, 0x77U};
  static constexpr size_t kHdrLen = 14U; // 8 sig + 4 fw_version + 2 num_patches

  if (!fw || !out) return Status::BadArgument;
  memset(out, 0, sizeof(*out));
  if (fwLen < kHdrLen + sizeof(kExtSig) + 3U) return Status::BadFormat;
  if (memcmp(fw, kSig, sizeof(kSig)) != 0) return Status::BadFormat;
  if (memcmp(fw + fwLen - sizeof(kExtSig), kExtSig, sizeof(kExtSig)) != 0) {
    return Status::BadFormat;
  }

  // Walk extension section backwards from kExtSig to locate project_id (opcode 0, len 1).
  int projectId = -1;
  size_t pos = fwLen - sizeof(kExtSig);
  while (pos >= kHdrLen + 3U) {
    const uint8_t opcode = fw[--pos];
    if (opcode == 0xffU) break;
    const uint8_t length = fw[--pos];
    if (length == 0U || pos < kHdrLen + length) return Status::BadFormat;
    if (opcode == 0U && length == 1U) {
      projectId = int(fw[--pos]);
      break;
    }
    pos -= length;
  }
  if (projectId < 0) return Status::BadFormat;
  if (expectedProjectId != 0xffU && uint8_t(projectId) != expectedProjectId) {
    return Status::UnsupportedChip;
  }

  const uint32_t fwVersion = readLe32(fw + 8U);
  const uint16_t numPatches = readLe16(fw + 12U);
  if (numPatches == 0U) return Status::BadFormat;
  const size_t tableEnd = kHdrLen + size_t(numPatches) * 8U;
  if (tableEnd > fwLen - sizeof(kExtSig)) return Status::BadFormat;

  const uint8_t *chipIds = fw + kHdrLen;
  const uint8_t *patchLens = chipIds + size_t(numPatches) * 2U;
  const uint8_t *patchOffs = patchLens + size_t(numPatches) * 2U;
  const uint16_t wantChipId = uint16_t(romVersion) + 1U;

  uint16_t foundLen = 0U;
  uint32_t foundOff = 0U;
  for (uint16_t i = 0U; i < numPatches; ++i) {
    const uint16_t cid = readLe16(chipIds + size_t(i) * 2U);
    if (cid == wantChipId) {
      foundLen = readLe16(patchLens + size_t(i) * 2U);
      foundOff = readLe32(patchOffs + size_t(i) * 4U);
      break;
    }
  }
  if (foundOff == 0U || foundLen < 4U) return Status::NotFound;
  if (size_t(foundOff) + size_t(foundLen) > fwLen) return Status::BadFormat;

  out->fwVersion = fwVersion;
  out->numPatches = numPatches;
  out->matchedChipId = wantChipId;
  out->patchOffset = foundOff;
  out->patchLength = foundLen;
  out->projectId = uint8_t(projectId);
  return Status::Ok;
}

inline Status validateRtlConfig(const uint8_t *cfg, size_t cfgLen) {
  if (!cfg || cfgLen < 6U) return Status::BadFormat;
  if (readLe32(cfg) != kRtlConfigMagic) return Status::BadFormat;
  const uint16_t bodyLen = readLe16(cfg + 4U);
  if (size_t(6U) + size_t(bodyLen) > cfgLen) return Status::BadFormat;
  return Status::Ok;
}

// Assemble final firmware + optional config blob matching btrtl.c:
//   [patch bytes (0..patchLen-5)] [fwVersion LE32 (4 B)] [optional config bytes]
inline Status assembleRtlImage(const uint8_t *fw, size_t fwLen, const RtlEpatchInfo &info,
                               const uint8_t *cfg, size_t cfgLen,
                               uint8_t *outBuf, size_t outCap, size_t *outLen) {
  if (!fw || !outBuf || !outLen || info.patchLength < 4U) return Status::BadArgument;
  if (size_t(info.patchOffset) + size_t(info.patchLength) > fwLen) return Status::BadFormat;
  if (cfg != nullptr && cfgLen > 0U) {
    const Status cst = validateRtlConfig(cfg, cfgLen);
    if (cst != Status::Ok) return cst;
  } else {
    cfgLen = 0U;
  }
  const size_t total = size_t(info.patchLength) + cfgLen;
  if (total > outCap) return Status::BufferTooSmall;
  memcpy(outBuf, fw + info.patchOffset, size_t(info.patchLength) - 4U);
  writeLe32(outBuf + size_t(info.patchLength) - 4U, info.fwVersion);
  if (cfgLen > 0U) {
    memcpy(outBuf + info.patchLength, cfg, cfgLen);
  }
  *outLen = total;
  return Status::Ok;
}

// Realtek 0xfc20 fragment indexing matching Linux btrtl.c:rtl_download_firmware.
// Note: fragCount = totalLen / 252 + 1 (always sends a final chunk with bit 7 set).
inline uint32_t rtlDownloadFragmentCount(size_t totalLen) {
  return uint32_t(totalLen / kRtlFragLen) + 1U;
}

struct RtlDownloadChunk {
  uint8_t index;
  uint8_t payloadLen;
  size_t srcOffset;
};

inline RtlDownloadChunk rtlDownloadChunkAt(size_t totalLen, uint32_t fragIdx) {
  const uint32_t fragCount = rtlDownloadFragmentCount(totalLen);
  // Sequence: 0, 1, ..., 0x7e, 0x7f, 1, 2, ..., 0x7e, 0x7f, 1, ...
  uint8_t seq = 0U;
  if (fragIdx == 0U) {
    seq = 0U;
  } else {
    seq = uint8_t(((fragIdx - 1U) % 0x7fU) + 1U);
  }
  const bool isLast = (fragIdx + 1U == fragCount);
  RtlDownloadChunk c = {};
  c.index = isLast ? uint8_t(seq | 0x80U) : seq;
  c.srcOffset = size_t(fragIdx) * kRtlFragLen;
  c.payloadLen = isLast ? uint8_t(totalLen % kRtlFragLen) : uint8_t(kRtlFragLen);
  return c;
}

// Synchronous HCI command helper interface for firmware download and bring-up.
// sendCmd sends raw HCI command [opcode_lo, opcode_hi, plen, params...] over EP0
// and returns the Command Complete parameter payload (after [evt=0x0e, plen, ncmd, op_lo, op_hi]).
struct HciSyncOps {
  void *ctx;
  Status (*cmdSync)(void *ctx, uint16_t opcode, const uint8_t *params, uint8_t plen,
                    uint8_t *rspOut, size_t rspCap, size_t *rspLen);
  Status (*cmdNoWait)(void *ctx, uint16_t opcode, const uint8_t *params, uint8_t plen);
  void (*sleepMs)(void *ctx, uint32_t ms);
};

struct LocalVersion {
  uint8_t status;
  uint8_t hciVer;
  uint16_t hciRev;
  uint8_t lmpVer;
  uint16_t manufacturer;
  uint16_t lmpSubver;
};

struct RtlBringUpReport {
  LocalVersion initialVer;
  LocalVersion finalVer;
  uint8_t romVersion;
  uint8_t keyId;
  uint8_t projectId;
  bool droppedOldFw;
  bool downloadedFw;
  uint32_t fragmentsSent;
  size_t imageBytes;
  uint8_t bdAddr[6];
  bool haveBdAddr;
};

inline Status hciReadLocalVersion(const HciSyncOps &ops, LocalVersion *out) {
  if (!ops.cmdSync || !out) return Status::BadArgument;
  memset(out, 0, sizeof(*out));
  uint8_t rsp[16] = {};
  size_t rspLen = 0U;
  const Status st = ops.cmdSync(ops.ctx, kHciOpReadLocalVersion, nullptr, 0U,
                                rsp, sizeof(rsp), &rspLen);
  if (st != Status::Ok) return st;
  if (rspLen < 9U) return Status::BadFormat;
  out->status = rsp[0];
  out->hciVer = rsp[1];
  out->hciRev = readLe16(rsp + 2U);
  out->lmpVer = rsp[4];
  out->manufacturer = readLe16(rsp + 5U);
  out->lmpSubver = readLe16(rsp + 7U);
  return (out->status == 0U) ? Status::Ok : Status::DeviceError;
}

inline Status rtlReadRomVersion(const HciSyncOps &ops, uint8_t *outVersion) {
  if (!ops.cmdSync || !outVersion) return Status::BadArgument;
  uint8_t rsp[8] = {};
  size_t rspLen = 0U;
  const Status st = ops.cmdSync(ops.ctx, kRtlOpReadRomVersion, nullptr, 0U,
                                rsp, sizeof(rsp), &rspLen);
  if (st != Status::Ok) return st;
  if (rspLen < 2U || rsp[0] != 0U) return Status::DeviceError;
  *outVersion = rsp[1];
  return Status::Ok;
}

inline Status rtlReadVendorReg16(const HciSyncOps &ops, const uint8_t param[5],
                                 uint8_t outVal[2]) {
  if (!ops.cmdSync || !param || !outVal) return Status::BadArgument;
  uint8_t rsp[8] = {};
  size_t rspLen = 0U;
  const Status st = ops.cmdSync(ops.ctx, kRtlOpReadReg16, param, 5U, rsp, sizeof(rsp), &rspLen);
  if (st != Status::Ok) return st;
  if (rspLen < 3U || rsp[0] != 0U) return Status::DeviceError;
  outVal[0] = rsp[1];
  outVal[1] = rsp[2];
  return Status::Ok;
}

inline Status rtlDownloadImage(const HciSyncOps &ops, const uint8_t *image, size_t imageLen,
                               uint32_t *fragmentsSentOut) {
  if (!ops.cmdSync || (!image && imageLen > 0U)) return Status::BadArgument;
  const uint32_t fragCount = rtlDownloadFragmentCount(imageLen);
  uint8_t cmdBuf[1U + kRtlFragLen] = {};
  uint8_t rsp[8] = {};
  for (uint32_t i = 0U; i < fragCount; ++i) {
    const RtlDownloadChunk chunk = rtlDownloadChunkAt(imageLen, i);
    cmdBuf[0] = chunk.index;
    if (chunk.payloadLen > 0U) {
      memcpy(cmdBuf + 1U, image + chunk.srcOffset, chunk.payloadLen);
    }
    size_t rspLen = 0U;
    const Status st = ops.cmdSync(ops.ctx, kRtlOpDownload, cmdBuf,
                                  uint8_t(chunk.payloadLen + 1U), rsp, sizeof(rsp), &rspLen);
    if (st != Status::Ok) return st;
    if (rspLen < 2U || rsp[0] != 0U) return Status::DeviceError;
  }
  if (fragmentsSentOut) *fragmentsSentOut = fragCount;
  return Status::Ok;
}

// Complete RTL8852BE bring-up sequence matching Linux btrtl.c:
//   1. Read local version (and drop stale FW via 0xfc66 if already patched).
//   2. Read ROM version (0xfc6d) and key_id (0xfc61 RTL_SEC_PROJ).
//   3. Parse epatch v1 + append optional config when key_id == 0.
//   4. Stream 252-byte 0xfc20 fragments.
//   5. Re-read local version & BD_ADDR (0x1009).
inline Status runRtl8852beBringUp(const HciSyncOps &ops,
                                  const uint8_t *fw, size_t fwLen,
                                  const uint8_t *cfg, size_t cfgLen,
                                  uint8_t *scratchBuf, size_t scratchCap,
                                  RtlBringUpReport *report) {
  if (!report || !scratchBuf) return Status::BadArgument;
  memset(report, 0, sizeof(*report));

  Status st = hciReadLocalVersion(ops, &report->initialVer);
  if (st != Status::Ok) return st;

  const bool isRom8852b = (report->initialVer.lmpSubver == kRtlRomLmp8852a &&
                           report->initialVer.hciRev == kRtlHciRev8852b);
  if (!isRom8852b) {
    // Already running RAM firmware (e.g. warm reboot from Linux): drop FW once
    // via 0xfc66 so we cleanly reload our known-good image (matching btrtl.c:1126).
    if (ops.cmdNoWait) {
      st = ops.cmdNoWait(ops.ctx, kRtlOpDropFw, nullptr, 0U);
      if (st != Status::Ok) return st;
      if (ops.sleepMs) ops.sleepMs(ops.ctx, 200U);
      report->droppedOldFw = true;
      st = hciReadLocalVersion(ops, &report->initialVer);
      if (st != Status::Ok) return st;
    }
  }

  if (report->initialVer.lmpSubver != kRtlRomLmp8852a ||
      report->initialVer.hciRev != kRtlHciRev8852b) {
    // If controller stayed in non-ROM version (unknown or already active), do not fail hard
    // only if it's already patched RAM firmware; otherwise reject unsupported silicon.
    return Status::UnsupportedChip;
  }

  st = rtlReadRomVersion(ops, &report->romVersion);
  if (st != Status::Ok) return st;

  uint8_t secReg[2] = {};
  st = rtlReadVendorReg16(ops, kRtlParamSecProj, secReg);
  if (st != Status::Ok) return st;
  report->keyId = secReg[0];

  RtlEpatchInfo epatch = {};
  st = parseRtlEpatchV1(fw, fwLen, report->romVersion, kRtlProjectId8852b, &epatch);
  if (st != Status::Ok) return st;
  report->projectId = epatch.projectId;

  const uint8_t *useCfg = (report->keyId == 0U) ? cfg : nullptr;
  const size_t useCfgLen = (report->keyId == 0U) ? cfgLen : 0U;
  st = assembleRtlImage(fw, fwLen, epatch, useCfg, useCfgLen,
                        scratchBuf, scratchCap, &report->imageBytes);
  if (st != Status::Ok) return st;

  st = rtlDownloadImage(ops, scratchBuf, report->imageBytes, &report->fragmentsSent);
  if (st != Status::Ok) return st;
  report->downloadedFw = true;

  st = hciReadLocalVersion(ops, &report->finalVer);
  if (st != Status::Ok) return st;

  uint8_t bdRsp[12] = {};
  size_t bdLen = 0U;
  if (ops.cmdSync(ops.ctx, kHciOpReadBdAddr, nullptr, 0U, bdRsp, sizeof(bdRsp), &bdLen) ==
          Status::Ok &&
      bdLen >= 7U && bdRsp[0] == 0U) {
    memcpy(report->bdAddr, bdRsp + 1U, 6U);
    report->haveBdAddr = true;
  }
  return Status::Ok;
}

// H4 TX stream parser (/dev/cu.BLTH -> USB EP0 CMD / EP2 Bulk ACL).
class H4TxParser {
  uint8_t fType = 0U;
  uint8_t fBuf[kHciMaxAclBytes] = {};
  size_t fPos = 0U;
  size_t fExpected = 0U;
  uint32_t fDesyncCount = 0U;

public:
  void reset() {
    fType = 0U;
    fPos = 0U;
    fExpected = 0U;
  }

  uint32_t desyncCount() const { return fDesyncCount; }

  // Feed arbitrary H4 byte slice; invokes onPacket(H4Type, payloadWithoutIndicator, len)
  // for each complete HCI Command / ACL / SCO packet.
  template <typename OnPacketFn>
  void feed(const uint8_t *data, size_t len, OnPacketFn onPacket) {
    for (size_t i = 0U; i < len; ++i) {
      const uint8_t b = data[i];
      if (fType == 0U) {
        if (b == kH4Cmd || b == kH4Acl || b == kH4Sco) {
          fType = b;
          fPos = 0U;
          fExpected = (b == kH4Acl) ? 4U : 3U;
        } else {
          ++fDesyncCount;
        }
        continue;
      }

      if (fPos < sizeof(fBuf)) {
        fBuf[fPos++] = b;
      }

      const size_t hdrLen = (fType == kH4Acl) ? 4U : 3U;
      if (fPos == hdrLen) {
        size_t payloadLen = 0U;
        if (fType == kH4Acl) {
          payloadLen = size_t(readLe16(fBuf + 2U));
        } else {
          payloadLen = size_t(fBuf[2U]);
        }
        const size_t total = hdrLen + payloadLen;
        if (total > sizeof(fBuf)) {
          ++fDesyncCount;
          reset();
          continue;
        }
        fExpected = total;
      }

      if (fPos == fExpected) {
        onPacket(static_cast<H4Type>(fType), fBuf, fPos);
        reset();
      }
    }
  }
};

// USB Interrupt IN (0x81, MPS 16) -> H4 Event (0x04 + header + payload) reassembler.
class UsbEventAssembler {
  uint8_t fBuf[1U + kHciMaxEvtBytes] = {};
  size_t fPos = 0U;
  size_t fExpected = 0U;
  uint32_t fErrorCount = 0U;

public:
  void reset() {
    fPos = 0U;
    fExpected = 0U;
  }

  uint32_t errorCount() const { return fErrorCount; }

  // Feed one USB Interrupt IN transfer chunk. Calls onH4(h4Bytes, h4Len) when a
  // complete H4 event frame [0x04, evt_code, plen, params...] is assembled.
  template <typename OnH4Fn>
  void feed(const uint8_t *data, size_t len, OnH4Fn onH4) {
    size_t off = 0U;
    while (off < len) {
      if (fPos == 0U) {
        fBuf[0] = kH4Evt;
        fPos = 1U;
        fExpected = 3U; // indicator + 2-byte HCI event header
      }
      const size_t need = fExpected - fPos;
      const size_t take = (len - off < need) ? (len - off) : need;
      memcpy(fBuf + fPos, data + off, take);
      fPos += take;
      off += take;

      if (fPos == 3U && fExpected == 3U) {
        const size_t total = 3U + size_t(fBuf[2]);
        if (total > sizeof(fBuf)) {
          ++fErrorCount;
          reset();
          break;
        }
        fExpected = total;
      }
      if (fPos == fExpected) {
        onH4(fBuf, fPos);
        reset();
      }
    }
  }
};

// USB Bulk IN (0x82, MPS 64) -> H4 ACL (0x02 + 4B header + payload) reassembler.
class UsbAclAssembler {
  uint8_t fBuf[1U + kHciMaxAclBytes] = {};
  size_t fPos = 0U;
  size_t fExpected = 0U;
  uint32_t fErrorCount = 0U;

public:
  void reset() {
    fPos = 0U;
    fExpected = 0U;
  }

  uint32_t errorCount() const { return fErrorCount; }

  template <typename OnH4Fn>
  void feed(const uint8_t *data, size_t len, OnH4Fn onH4) {
    size_t off = 0U;
    while (off < len) {
      if (fPos == 0U) {
        fBuf[0] = kH4Acl;
        fPos = 1U;
        fExpected = 5U; // indicator + 4-byte HCI ACL header
      }
      const size_t need = fExpected - fPos;
      const size_t take = (len - off < need) ? (len - off) : need;
      memcpy(fBuf + fPos, data + off, take);
      fPos += take;
      off += take;

      if (fPos == 5U && fExpected == 5U) {
        const size_t total = 5U + size_t(readLe16(fBuf + 3U));
        if (total > sizeof(fBuf)) {
          ++fErrorCount;
          reset();
          break;
        }
        fExpected = total;
      }
      if (fPos == fExpected) {
        onH4(fBuf, fPos);
        reset();
      }
    }
  }
};

} // namespace orin_bt
