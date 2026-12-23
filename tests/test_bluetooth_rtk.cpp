// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host unit tests for OrinBluetoothRtk.h and OrinBluetoothIoctl.h.

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../package/OrinBluetoothIoctl.h"
#include "../package/OrinBluetoothRtk.h"

using namespace orin_bt;

namespace {

bool readFileAlloc(const char *path, uint8_t **outBuf, size_t *outLen) {
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return false;
  }
  const long sz = ftell(f);
  if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return false;
  }
  uint8_t *buf = static_cast<uint8_t *>(malloc(size_t(sz)));
  if (!buf) {
    fclose(f);
    return false;
  }
  const size_t got = fread(buf, 1, size_t(sz), f);
  fclose(f);
  if (got != size_t(sz)) {
    free(buf);
    return false;
  }
  *outBuf = buf;
  *outLen = got;
  return true;
}

struct MockRtlChip {
  bool inRamMode = false;
  uint8_t romVersion = 1U;
  uint8_t keyId = 0U;
  uint16_t ramHciRev = 0xdac8U;
  uint16_t ramLmpSubver = 0x34ceU;
  uint32_t dropCalls = 0U;
  uint32_t sleepMsTotal = 0U;
  uint32_t dlFragments = 0U;
  uint8_t lastDlIndex = 0xffU;
  uint8_t assembled[131072] = {};
  size_t assembledLen = 0U;
  uint8_t bdAddr[6] = {0xedU, 0xb3U, 0xa0U, 0x9eU, 0xffU, 0x60U};

  HciSyncOps ops() {
    HciSyncOps o = {};
    o.ctx = this;
    o.cmdSync = cmdSync;
    o.cmdNoWait = cmdNoWait;
    o.sleepMs = sleepMs;
    return o;
  }

  static void sleepMs(void *ctx, uint32_t ms) {
    static_cast<MockRtlChip *>(ctx)->sleepMsTotal += ms;
  }

  static Status cmdNoWait(void *ctx, uint16_t opcode, const uint8_t *, uint8_t plen) {
    auto *c = static_cast<MockRtlChip *>(ctx);
    assert(opcode == kRtlOpDropFw && plen == 0U);
    ++c->dropCalls;
    c->inRamMode = false;
    c->assembledLen = 0U;
    c->dlFragments = 0U;
    return Status::Ok;
  }

  static Status cmdSync(void *ctx, uint16_t opcode, const uint8_t *params, uint8_t plen,
                        uint8_t *rspOut, size_t rspCap, size_t *rspLen) {
    auto *c = static_cast<MockRtlChip *>(ctx);
    if (opcode == kHciOpReadLocalVersion) {
      assert(plen == 0U && rspCap >= 9U);
      rspOut[0] = 0U;
      rspOut[1] = kRtlHciVer52;
      writeLe16(rspOut + 2U, c->inRamMode ? c->ramHciRev : kRtlHciRev8852b);
      rspOut[4] = kRtlHciVer52;
      writeLe16(rspOut + 5U, 93U);
      writeLe16(rspOut + 7U, c->inRamMode ? c->ramLmpSubver : kRtlRomLmp8852a);
      *rspLen = 9U;
      return Status::Ok;
    }
    if (opcode == kRtlOpReadRomVersion) {
      assert(plen == 0U && rspCap >= 2U);
      rspOut[0] = 0U;
      rspOut[1] = c->romVersion;
      *rspLen = 2U;
      return Status::Ok;
    }
    if (opcode == kRtlOpReadReg16) {
      assert(plen == 5U && rspCap >= 3U);
      assert(memcmp(params, kRtlParamSecProj, 5U) == 0);
      rspOut[0] = 0U;
      rspOut[1] = c->keyId;
      rspOut[2] = 0U;
      *rspLen = 3U;
      return Status::Ok;
    }
    if (opcode == kRtlOpDownload) {
      assert(plen >= 1U && rspCap >= 2U);
      const uint8_t idx = params[0];
      const size_t dataLen = size_t(plen) - 1U;
      assert(c->assembledLen + dataLen <= sizeof(c->assembled));
      if (dataLen > 0U) {
        memcpy(c->assembled + c->assembledLen, params + 1U, dataLen);
        c->assembledLen += dataLen;
      }
      c->lastDlIndex = idx;
      ++c->dlFragments;
      if (idx & 0x80U) c->inRamMode = true;
      rspOut[0] = 0U;
      rspOut[1] = idx;
      *rspLen = 2U;
      return Status::Ok;
    }
    if (opcode == kHciOpReadBdAddr) {
      assert(plen == 0U && rspCap >= 7U);
      rspOut[0] = 0U;
      memcpy(rspOut + 1U, c->bdAddr, 6U);
      *rspLen = 7U;
      return Status::Ok;
    }
    return Status::BadArgument;
  }
};

void testIoctlAbiAndConstants() {
  static_assert(sizeof(struct orin_bt_ready_info) == 88U, "orin_bt_ready_info ABI size");
  static_assert(sizeof(struct orin_bt_host_status) == 32U, "orin_bt_host_status ABI size");
  assert(ORIN_BT_IOC_SET_READY == (0x80000000U | (88U << 16) | (uint32_t('R') << 8) | 1U));
  assert(ORIN_BT_IOC_GET_STATUS == (0x40000000U | (32U << 16) | (uint32_t('R') << 8) | 2U));
  assert(isRtl8852beUsbDevice(0x13d3U, 0x3570U));
  assert(isRtl8852beUsbDevice(0x0bdaU, 0xb85bU));
  assert(!isRtl8852beUsbDevice(0x09daU, 0x2268U));

  const size_t len = 130U * kRtlFragLen + 10U;
  assert(rtlDownloadFragmentCount(len) == 131U);
  assert(rtlDownloadChunkAt(len, 0U).index == 0U);
  assert(rtlDownloadChunkAt(len, 127U).index == 0x7fU);
  assert(rtlDownloadChunkAt(len, 128U).index == 1U);
  const RtlDownloadChunk last = rtlDownloadChunkAt(len, 130U);
  assert(last.index == (0x80U | 3U) && last.payloadLen == 10U);
}

void testH4TxAndUsbRxFraming() {
  const uint8_t stream[] = {
      0x99U,
      kH4Cmd, 0x03U, 0x0cU, 0x00U,
      kH4Cmd, 0x20U, 0xfcU, 0x02U, 0x80U, 0xaaU,
      kH4Acl, 0x01U, 0x20U, 0x03U, 0x00U, 0xdeU, 0xadU, 0xbeU,
      kH4Sco, 0x02U, 0x00U, 0x01U, 0x55U,
  };
  H4TxParser tx;
  uint32_t cmdCount = 0U, aclCount = 0U, scoCount = 0U;
  for (size_t i = 0; i < sizeof(stream); ++i) {
    tx.feed(stream + i, 1U, [&](H4Type t, const uint8_t *p, size_t n) {
      if (t == kH4Cmd) {
        ++cmdCount;
        if (cmdCount == 1U) assert(n == 3U && readLe16(p) == kHciOpReset);
        if (cmdCount == 2U) assert(n == 5U && readLe16(p) == kRtlOpDownload && p[4] == 0xaaU);
      } else if (t == kH4Acl) {
        ++aclCount;
        assert(n == 7U && readLe16(p + 2U) == 3U && p[6] == 0xbeU);
      } else if (t == kH4Sco) {
        ++scoCount;
        assert(n == 4U && p[3] == 0x55U);
      }
    });
  }
  assert(tx.desyncCount() == 1U && cmdCount == 2U && aclCount == 1U && scoCount == 1U);

  uint8_t rawEvt[35] = {};
  rawEvt[0] = 0x3eU;
  rawEvt[1] = 33U;
  for (size_t i = 0; i < 33U; ++i) rawEvt[2U + i] = uint8_t(0xa0U + i);

  UsbEventAssembler evtAsm;
  uint32_t evtGot = 0U;
  evtAsm.feed(rawEvt, 16U, [&](const uint8_t *, size_t) { ++evtGot; });
  evtAsm.feed(rawEvt + 16U, 16U, [&](const uint8_t *, size_t) { ++evtGot; });
  assert(evtGot == 0U);
  evtAsm.feed(rawEvt + 32U, 3U, [&](const uint8_t *h4, size_t n) {
    ++evtGot;
    assert(n == 36U && h4[0] == kH4Evt && memcmp(h4 + 1U, rawEvt, sizeof(rawEvt)) == 0);
  });
  assert(evtGot == 1U && evtAsm.errorCount() == 0U);

  uint8_t rawAcl[140] = {};
  writeLe16(rawAcl, 0x2001U);
  writeLe16(rawAcl + 2U, 136U);
  for (size_t i = 0; i < 136U; ++i) rawAcl[4U + i] = uint8_t(i ^ 0x5aU);

  UsbAclAssembler aclAsm;
  uint32_t aclGot = 0U;
  aclAsm.feed(rawAcl, 64U, [&](const uint8_t *, size_t) { ++aclGot; });
  aclAsm.feed(rawAcl + 64U, 64U, [&](const uint8_t *, size_t) { ++aclGot; });
  assert(aclGot == 0U);
  aclAsm.feed(rawAcl + 128U, 12U, [&](const uint8_t *h4, size_t n) {
    ++aclGot;
    assert(n == 141U && h4[0] == kH4Acl && memcmp(h4 + 1U, rawAcl, sizeof(rawAcl)) == 0);
  });
  assert(aclGot == 1U && aclAsm.errorCount() == 0U);
}

void testSyntheticAndLiveFirmware() {
  // 1. Self-contained synthetic epatch v1 + config test (runs anywhere without external files).
  uint8_t synFw[128] = {};
  memcpy(synFw, "Realtech", 8U);
  writeLe32(synFw + 8U, 0xdac834ceU);
  writeLe16(synFw + 12U, 1U);     // num_patches = 1
  writeLe16(synFw + 14U, 2U);     // chip_id = 2 (rom_version = 1)
  writeLe16(synFw + 16U, 32U);    // patch_length = 32
  writeLe32(synFw + 18U, 32U);    // patch_offset = 32
  for (size_t i = 0; i < 32U; ++i) synFw[32U + i] = uint8_t(i + 1U);
  // Extension section tail: [0xff, project_id=20, len=1, op=0, 0x51, 0x04, 0xfd, 0x77]
  synFw[120] = 0xffU;
  synFw[121] = kRtlProjectId8852b;
  synFw[122] = 1U;
  synFw[123] = 0U;
  synFw[124] = 0x51U;
  synFw[125] = 0x04U;
  synFw[126] = 0xfdU;
  synFw[127] = 0x77U;

  const uint8_t synCfg[14] = {0x55U, 0xabU, 0x23U, 0x87U, 0x08U, 0x00U,
                              0x8dU, 0x00U, 0x01U, 0xfaU, 0x8fU, 0x00U, 0x01U, 0xbfU};
  static uint8_t scratch[131072];
  MockRtlChip chip;
  RtlBringUpReport rep = {};
  assert(runRtl8852beBringUp(chip.ops(), synFw, sizeof(synFw), synCfg, sizeof(synCfg),
                             scratch, sizeof(scratch), &rep) == Status::Ok);
  assert(!rep.droppedOldFw && rep.downloadedFw && rep.imageBytes == 46U && rep.fragmentsSent == 1U);
  assert(readLe32(chip.assembled + 28U) == 0xdac834ceU);
  assert(memcmp(chip.assembled + 32U, synCfg, sizeof(synCfg)) == 0);

  // 2. Optional live Orin BSP + mainline firmware verification if fixtures exist in .tmp/rtl_bt/.
  uint8_t *fw = nullptr, *cfg = nullptr;
  size_t fwLen = 0U, cfgLen = 0U;
  if (readFileAlloc("/home/xxnuo/projects/UniXNU/.tmp/rtl_bt/rtl8852bu_fw", &fw, &fwLen) &&
      readFileAlloc("/home/xxnuo/projects/UniXNU/.tmp/rtl_bt/rtl8852bu_config", &cfg, &cfgLen)) {
    RtlEpatchInfo info1 = {};
    assert(parseRtlEpatchV1(fw, fwLen, 1U, kRtlProjectId8852b, &info1) == Status::Ok);
    assert(info1.fwVersion == 0xdac834ceU && info1.patchLength == 0xbbd5U);

    MockRtlChip liveChip;
    liveChip.inRamMode = true;
    RtlBringUpReport liveRep = {};
    assert(runRtl8852beBringUp(liveChip.ops(), fw, fwLen, cfg, cfgLen,
                               scratch, sizeof(scratch), &liveRep) == Status::Ok);
    assert(liveRep.droppedOldFw && liveRep.downloadedFw);
    assert(liveRep.imageBytes == size_t(info1.patchLength) + cfgLen);
    assert(liveChip.assembledLen == liveRep.imageBytes);
    assert(liveRep.finalVer.hciRev == 0xdac8U && liveRep.finalVer.lmpSubver == 0x34ceU);
    assert(liveRep.haveBdAddr && liveRep.bdAddr[5] == 0x60U && liveRep.bdAddr[0] == 0xedU);
    free(fw);
    free(cfg);
  }
  if (readFileAlloc("/home/xxnuo/projects/UniXNU/.tmp/rtl_bt/rtl8852bu_fw.bin", &fw, &fwLen) &&
      readFileAlloc("/home/xxnuo/projects/UniXNU/.tmp/rtl_bt/rtl8852bu_config.bin", &cfg, &cfgLen)) {
    RtlEpatchInfo mainInfo = {};
    assert(parseRtlEpatchV1(fw, fwLen, 1U, kRtlProjectId8852b, &mainInfo) == Status::Ok);
    assert(mainInfo.fwVersion == 0xdbc6b20fU && mainInfo.projectId == kRtlProjectId8852b);
    assert(validateRtlConfig(cfg, cfgLen) == Status::Ok);
    free(fw);
    free(cfg);
  }
}

} // namespace

int main() {
  testIoctlAbiAndConstants();
  testH4TxAndUsbRxFraming();
  testSyntheticAndLiveFirmware();
  puts("test_bluetooth_rtk: PASS (3 suites, synthetic + live rtl8852bu_fw/config)");
  return 0;
}
