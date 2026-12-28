// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-C++ Tegra234 DCE R5 (dce@0d800000) HSP Bootstrap, Tegra IVC Transport,
// DCE Admin IPC, and DCE RM RPC Protocol Engine for Jetson AGX Orin 64G.
//
// All register offsets, mailbox assignments, IVC header layout, Admin commands,
// and RM RPC structs are verified directly against official NVIDIA sources:
//   - linux-nv-oot/drivers/platform/tegra/dce/include/hw/t234/hw_hsp_dce.h
//   - linux-nv-oot/drivers/platform/tegra/dce/include/interface/{dce-interface.h,dce-boot-cmds.h,dce-admin-cmds.h,dce-ipc-header.h,dce-core-interface-ipc-types.h}
//   - linux-nv-oot/drivers/platform/tegra/dce/{dce-bootstrap.c,dce-admin.c,dce-ipc.c,dce-mailbox.c}
//   - linux-noble/drivers/firmware/tegra/ivc.c
//   - nv-kernel-display-driver/src/nvidia/src/kernel/gpu/dce_client/dce_client_rpc.c
//   - nv-kernel-display-driver/src/nvidia/generated/{g_rpc-message-header.h,g_rpc-structures.h}
//   - nv-kernel-display-driver/src/nvidia/inc/kernel/vgpu/{rpc_headers.h,rpc_global_enums.h}
//
// Strictly zero STL, exceptions, RTTI, or floating point (safe in both XNU
// arm64e kernel and Linux host unit tests).
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "OrinDisplayRegs.h"

namespace orin_dce {

using orin_disp::MmioOps;

// ---------------------------------------------------------------------------
// Tegra234 DCE HSP Hardware Map (relative to dce@0d800000)
// ---------------------------------------------------------------------------
static constexpr uint64_t kDceBasePhys        = 0x0D800000ULL;
static constexpr uint32_t kDceGicSpiCcplex    = 377U; // DT interrupts[1]: GIC SPI 377 -> INTID 409
static constexpr uint32_t kDceIntidCcplex     = 32U + kDceGicSpiCcplex; // 409
static constexpr uint32_t kDceCcplexHspIeIdx  = 1U;   // CCPLEX_HSP_IE = 1

static constexpr uint32_t kHspBaseOff         = 0x150000U;
static constexpr uint32_t kHspSpanBytes       = 0x090000U; // 0x150000..0x1DFFFF

// Offsets relative to kDceBasePhys + kHspBaseOff (0x0D950000)
static constexpr inline uint32_t hspIntIeOff(uint32_t ieIdx)     { return 0x00100U + ieIdx * 4U; } // 0x150104 for IE1
static constexpr uint32_t kHspIntIrOff                           = 0x00304U;                       // 0x150304
static constexpr inline uint32_t hspSmOff(uint32_t mb)           { return 0x10000U + mb * 0x8000U; } // 0x160000+mb*0x8000
static constexpr inline uint32_t hspSmFullIeOff(uint32_t mb)     { return hspSmOff(mb) + 0x4U; }
static constexpr inline uint32_t hspSmEmptyIeOff(uint32_t mb)    { return hspSmOff(mb) + 0x8U; }
static constexpr inline uint32_t hspSsStateOff(uint32_t ss)      { return 0x50000U + ss * 0x10000U; } // 0x1A0000
static constexpr inline uint32_t hspSsSetOff(uint32_t ss)        { return hspSsStateOff(ss) + 0x4U; }
static constexpr inline uint32_t hspSsClrOff(uint32_t ss)        { return hspSsStateOff(ss) + 0x8U; }

// DCE HSP Mailbox IDs (dce-interface.h)
static constexpr uint32_t kMboxFromDceRm           = 0U;
static constexpr uint32_t kMboxToDceRm             = 1U;
static constexpr uint32_t kMboxToDceRmEventNotify  = 2U; // DCE_MBOX_FROM_DCE_RM_EVENT_NOTIFY (to_d in dce-ipc.c)
static constexpr uint32_t kMboxFromDceRmEvent      = 3U; // DCE_MBOX_TO_DCE_RM_EVENT_NOTIFY   (from_d in dce-ipc.c)
static constexpr uint32_t kMboxFromDceAdmin        = 4U;
static constexpr uint32_t kMboxToDceAdmin          = 5U;
static constexpr uint32_t kMboxBootCmd             = 6U;
static constexpr uint32_t kMboxIrq                 = 7U;

static constexpr uint32_t kHspMboxFullShift        = 8U;
static constexpr uint32_t kMboxTagBit              = 1U << 31;

// DCE_BOOT_SEMA (SS0) bits
static constexpr uint32_t kSemaBootComplete        = 1U << 0;
static constexpr uint32_t kSemaHalted              = 1U << 1;
static constexpr uint32_t kSemaBootInt             = 1U << 31;

// DCE_MBOX_IRQ status fields
static constexpr uint32_t kIrqStatusTypeIrq        = 0U;
static constexpr uint32_t kIrqStatusTypeBootCmd    = 1U;
static constexpr uint32_t kBootCmdErrFlag          = 1U << 23;

static constexpr inline uint32_t irqStatusType(uint32_t v) { return (v >> 27) & 0xFU; }
static constexpr inline uint32_t irqStatusCode(uint32_t v) { return v & 0x00FFFFFFU; }

// ---------------------------------------------------------------------------
// DCE Bootstrap Commands (dce-boot-cmds.h)
// ---------------------------------------------------------------------------
static constexpr uint32_t kBootCmdVersion          = 0x00U;
static constexpr uint32_t kBootCmdSetSid           = 0x01U;
static constexpr uint32_t kBootCmdChannelInit      = 0x02U;
static constexpr uint32_t kBootCmdSetAddr          = 0x03U;
static constexpr uint32_t kBootCmdGetFsize         = 0x04U;
static constexpr uint32_t kBootCmdSetNframes       = 0x05U;
static constexpr uint32_t kBootCmdReset            = 0x06U;
static constexpr uint32_t kBootCmdLock             = 0x07U;
static constexpr uint32_t kBootCmdSetAstLength     = 0x08U;
static constexpr uint32_t kBootCmdSetAstIova       = 0x09U;
static constexpr uint32_t kBootCmdSetFsize         = 0x0AU;

static constexpr inline uint32_t encodeBootCmd(uint32_t cmd, uint32_t parm = 0U,
                                               uint32_t hilo = 0U, uint32_t rdwr = 0U) {
    return kMboxTagBit |
           ((cmd & 0xFU) << 27) |
           ((hilo & 0x1U) << 25) |
           ((rdwr & 0x1U) << 24) |
           (parm & 0x000FFFFFU);
}

// ---------------------------------------------------------------------------
// Tegra IVC Channel (64-byte cacheline-aligned header + ring frames)
// Matches linux-noble/drivers/firmware/tegra/ivc.c & dce-os-ivc.c.
// ---------------------------------------------------------------------------
static constexpr uint32_t kIvcAlign        = 64U;
static constexpr uint32_t kIvcStateEstab   = 0U;
static constexpr uint32_t kIvcStateSync    = 1U;
static constexpr uint32_t kIvcStateAck     = 2U;

struct alignas(64) TegraIvcHeader {
    union {
        struct {
            uint32_t count;
            uint32_t state;
        };
        uint8_t pad[kIvcAlign];
    } tx;
    union {
        uint32_t count;
        uint8_t pad[kIvcAlign];
    } rx;
};
static_assert(sizeof(TegraIvcHeader) == 128U, "TegraIvcHeader must be 128 bytes");

struct DceIpcHeader {
    uint32_t length;
};

static constexpr inline uint32_t ivcAlignUp(uint32_t sz) {
    return (sz + (kIvcAlign - 1U)) & ~(kIvcAlign - 1U);
}

static constexpr inline uint32_t ivcQueueSize(uint32_t nframes, uint32_t frameSz) {
    return static_cast<uint32_t>(sizeof(TegraIvcHeader)) + nframes * ivcAlignUp(frameSz);
}

// IPC channel frame parameters (dce-ipc.h / dce-admin-cmds.h)
static constexpr uint32_t kDceIpcTypeAdmin        = 0U;
static constexpr uint32_t kDceIpcTypeDispRm       = 1U;
static constexpr uint32_t kDceIpcTypeRmNotify     = 3U;

static constexpr uint32_t kAdminNframes           = 4U;
static constexpr uint32_t kAdminFsize             = 2048U;
static constexpr uint32_t kDispRmNframes          = 1U;
static constexpr uint32_t kDispRmFsize            = 4096U;
static constexpr uint32_t kRmNotifyNframes        = 4U;
static constexpr uint32_t kRmNotifyFsize          = 4096U;

struct DceIpcChannelSlice {
    uint32_t rxOff;
    uint32_t txOff;
    uint32_t qSize;
    uint32_t nframes;
    uint32_t frameSz;
};

struct DceIpcRegionLayout {
    DceIpcChannelSlice admin;
    DceIpcChannelSlice disprm;
    DceIpcChannelSlice rmNotify;
    uint32_t usedBytes;
    uint32_t astSizePow2; // AST window size must be power-of-2
};

static constexpr inline uint32_t nextPow2(uint32_t v) {
    uint32_t p = 4096U;
    while (p < v && p < 0x80000000U) p <<= 1U;
    return p;
}

static constexpr inline DceIpcRegionLayout computeDceIpcLayout() {
    DceIpcRegionLayout l = {};
    uint32_t off = 0U;

    auto allocSlice = [&](uint32_t nframes, uint32_t fsize) -> DceIpcChannelSlice {
        const uint32_t alignedFsz = ivcAlignUp(fsize);
        const uint32_t qsz = ivcQueueSize(nframes, alignedFsz);
        DceIpcChannelSlice s = {off, off + qsz, qsz, nframes, alignedFsz};
        off += 2U * qsz;
        return s;
    };

    l.admin    = allocSlice(kAdminNframes, kAdminFsize);
    l.disprm   = allocSlice(kDispRmNframes, kDispRmFsize);
    l.rmNotify = allocSlice(kRmNotifyNframes, kRmNotifyFsize);
    l.usedBytes = off;
    l.astSizePow2 = nextPow2(off);
    return l;
}

// Pure-C++ bidirectional Tegra IVC ring operating on coherent memory
struct TegraIvcChannel {
    volatile uint8_t *rxBase = nullptr; // Written by DCE, read by CCPLEX
    volatile uint8_t *txBase = nullptr; // Written by CCPLEX, read by DCE
    uint64_t rxIova = 0ULL;
    uint64_t txIova = 0ULL;
    uint32_t nframes = 0U;
    uint32_t frameSz = 0U;
    uint32_t txPos = 0U;
    uint32_t rxPos = 0U;
    bool synced = false;

    void init(uint8_t *regionBase, uint64_t regionIova, const DceIpcChannelSlice &s) {
        rxBase  = regionBase + s.rxOff;
        txBase  = regionBase + s.txOff;
        rxIova  = regionIova + s.rxOff;
        txIova  = regionIova + s.txOff;
        nframes = s.nframes;
        frameSz = s.frameSz;
        txPos   = 0U;
        rxPos   = 0U;
        synced  = false;
        __builtin_memset(regionBase + s.rxOff, 0, s.qSize);
        __builtin_memset(regionBase + s.txOff, 0, s.qSize);
    }

    volatile TegraIvcHeader *rxHdr() const { return reinterpret_cast<volatile TegraIvcHeader *>(rxBase); }
    volatile TegraIvcHeader *txHdr() const { return reinterpret_cast<volatile TegraIvcHeader *>(txBase); }

    void resetStart() {
        txHdr()->tx.state = kIvcStateSync;
        synced = false;
    }

    // Matches linux-noble/drivers/firmware/tegra/ivc.c::tegra_ivc_notified().
    // Returns true ONLY once BOTH local tx.state and peer rx->tx.state are ESTABLISHED.
    bool pollNotified() {
        volatile TegraIvcHeader *tx = txHdr();
        volatile TegraIvcHeader *rx = rxHdr();
        const uint32_t txSt = tx->tx.state;
        const uint32_t rxSt = rx->tx.state;
        if (rxSt == kIvcStateSync) {
            tx->tx.count = 0U;
            rx->rx.count = 0U;
            txPos = 0U;
            rxPos = 0U;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            tx->tx.state = kIvcStateAck;
            synced = false;
            return false;
        }
        if (txSt == kIvcStateSync && rxSt == kIvcStateAck) {
            tx->tx.count = 0U;
            rx->rx.count = 0U;
            txPos = 0U;
            rxPos = 0U;
            __atomic_thread_fence(__ATOMIC_RELEASE);
            tx->tx.state = kIvcStateEstab;
            synced = false;
            return false;
        }
        if (txSt == kIvcStateAck) {
            __atomic_thread_fence(__ATOMIC_RELEASE);
            tx->tx.state = kIvcStateEstab;
            synced = false;
            return false;
        }
        synced = (txSt == kIvcStateEstab && rxSt == kIvcStateEstab);
        return synced;
    }

    bool canWrite() const {
        if (!txBase || nframes == 0U || txHdr()->tx.state != kIvcStateEstab) return false;
        const uint32_t w = txHdr()->tx.count;
        const uint32_t r = txHdr()->rx.count;
        return (w - r) < nframes;
    }

    bool canRead() const {
        if (!rxBase || nframes == 0U || txHdr()->tx.state != kIvcStateEstab) return false;
        const uint32_t w = rxHdr()->tx.count;
        const uint32_t r = rxHdr()->rx.count;
        return (w != r) && ((w - r) <= nframes);
    }

    bool writeFrame(const void *payload, uint32_t len, bool withIpcHdr = true) {
        if (!canWrite()) return false;
        const uint32_t hdrBytes = withIpcHdr ? static_cast<uint32_t>(sizeof(DceIpcHeader)) : 0U;
        if (hdrBytes + len > frameSz) return false;
        uint8_t *dst = const_cast<uint8_t *>(txBase) + sizeof(TegraIvcHeader) + txPos * frameSz;
        if (withIpcHdr) {
            DceIpcHeader hdr = {len};
            __builtin_memcpy(dst, &hdr, sizeof(hdr));
            dst += sizeof(hdr);
        }
        if (payload && len > 0U) {
            __builtin_memcpy(dst, payload, len);
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        txHdr()->tx.count = txHdr()->tx.count + 1U;
        txPos = (txPos + 1U >= nframes) ? 0U : (txPos + 1U);
        return true;
    }

    bool readFrame(void *outBuf, uint32_t maxLen, uint32_t *outLen, bool withIpcHdr = true) {
        if (!canRead()) return false;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        const uint8_t *src = const_cast<const uint8_t *>(rxBase) + sizeof(TegraIvcHeader) + rxPos * frameSz;
        uint32_t copyLen = maxLen;
        if (withIpcHdr) {
            DceIpcHeader hdr = {};
            __builtin_memcpy(&hdr, src, sizeof(hdr));
            src += sizeof(hdr);
            if (hdr.length > frameSz) {
                // Corrupt header: still advance rx.count so ring cannot wedge.
                __atomic_thread_fence(__ATOMIC_RELEASE);
                rxHdr()->rx.count = rxHdr()->rx.count + 1U;
                rxPos = (rxPos + 1U >= nframes) ? 0U : (rxPos + 1U);
                return false;
            }
            const uint32_t maxPayload = frameSz - static_cast<uint32_t>(sizeof(DceIpcHeader));
            const uint32_t avail = (hdr.length <= maxPayload) ? hdr.length : maxPayload;
            copyLen = (avail <= maxLen) ? avail : maxLen;
        }
        if (outBuf && copyLen > 0U) {
            __builtin_memcpy(outBuf, src, copyLen);
        }
        if (outLen) *outLen = copyLen;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        rxHdr()->rx.count = rxHdr()->rx.count + 1U;
        rxPos = (rxPos + 1U >= nframes) ? 0U : (rxPos + 1U);
        return true;
    }
};

// ---------------------------------------------------------------------------
// DCE HSP Bootstrap Sequence Builder (dce-bootstrap.c)
// ---------------------------------------------------------------------------
static constexpr uint32_t kBootstrapStepCount = 14U;

struct DceBootstrapPlan {
    uint32_t cmds[kBootstrapStepCount];
    uint32_t count;
};

static inline DceBootstrapPlan buildBootstrapPlan(uint32_t dceSid,
                                                  uint64_t astIova, uint32_t astSize,
                                                  const TegraIvcChannel &adminCh) {
    DceBootstrapPlan p = {};
    auto push = [&](uint32_t c) { p.cmds[p.count++] = c; };
    push(encodeBootCmd(kBootCmdVersion));
    push(encodeBootCmd(kBootCmdSetSid, dceSid));
    push(encodeBootCmd(kBootCmdSetAstLength, astSize >> 20, 1U));
    push(encodeBootCmd(kBootCmdSetAstLength, astSize, 0U));
    push(encodeBootCmd(kBootCmdSetAstIova, static_cast<uint32_t>(astIova >> 20), 1U));
    push(encodeBootCmd(kBootCmdSetAstIova, static_cast<uint32_t>(astIova), 0U));
    // Note: DCE reads from CCPLEX's tx_iova (rdwr=0) and writes to CCPLEX's rx_iova (rdwr=1).
    push(encodeBootCmd(kBootCmdSetAddr, static_cast<uint32_t>(adminCh.txIova >> 20), 1U, 0U));
    push(encodeBootCmd(kBootCmdSetAddr, static_cast<uint32_t>(adminCh.txIova), 0U, 0U));
    push(encodeBootCmd(kBootCmdSetAddr, static_cast<uint32_t>(adminCh.rxIova >> 20), 1U, 1U));
    push(encodeBootCmd(kBootCmdSetAddr, static_cast<uint32_t>(adminCh.rxIova), 0U, 1U));
    push(encodeBootCmd(kBootCmdGetFsize));
    push(encodeBootCmd(kBootCmdSetNframes, adminCh.nframes));
    push(encodeBootCmd(kBootCmdSetFsize, adminCh.frameSz));
    push(encodeBootCmd(kBootCmdChannelInit));
    return p;
}

// ---------------------------------------------------------------------------
// DCE Admin IPC Wire Messages (dce-admin-cmds.h, 8-byte aligned for R5 & ARM64)
// ---------------------------------------------------------------------------
static constexpr uint32_t kAdminCmdVersion       = 0x00U;
static constexpr uint32_t kAdminCmdGetFwVersion  = 0x02U;
static constexpr uint32_t kAdminCmdEcho          = 0x03U;
static constexpr uint32_t kAdminCmdIpcCreate     = 0x07U;
static constexpr uint32_t kAdminCmdSetLogging    = 0x0AU;
static constexpr uint32_t kAdminCmdGetLogInfo    = 0x0BU;
static constexpr uint32_t kAdminCmdRmBootstrap   = 0x15U;
static constexpr uint32_t kAdminCmdDeinit        = 0x1CU;
static constexpr uint32_t kDceErrCoreSuccess     = 0x00000000U;

static constexpr uint32_t kAdminLogFlClearBuf    = 1U << 0;
static constexpr uint32_t kAdminLogFlSetIova     = 1U << 1;
static constexpr uint32_t kAdminLogFlSetLvl      = 1U << 2;

struct DceAdminSetLogInfo {
    uint32_t flags;
    uint32_t pad0;
    uint64_t iova;
    uint32_t buffSize;
    uint32_t logLevel;
    uint32_t streamId;
    uint32_t pad1;
};
static_assert(sizeof(DceAdminSetLogInfo) == 32U, "DceAdminSetLogInfo ABI mismatch");

struct DceAdminGetLogInfo {
    uint64_t bytesWritten;
    uint32_t offset;
    uint32_t pad0;
};
static_assert(sizeof(DceAdminGetLogInfo) == 16U, "DceAdminGetLogInfo ABI mismatch");

struct DceAdminLogArgs {
    DceAdminSetLogInfo setLogInfo;
    DceAdminGetLogInfo getLogInfo;
};
static_assert(sizeof(DceAdminLogArgs) == 48U, "DceAdminLogArgs ABI mismatch");

struct DceLogBufferHeader {
    uint32_t version;
    uint32_t headerSize;
    uint32_t flag;
    uint32_t circBufSize;
    uint32_t isEncodedLog;
    uint32_t reserved32;
    uint64_t reserved64;
    uint64_t totalBytesWritten;
};
static_assert(sizeof(DceLogBufferHeader) == 40U, "DceLogBufferHeader ABI mismatch");

struct DceAdminFwVersionInfo {
    uint32_t bootstrapInterface;
    uint32_t adminInterface;
    uint32_t driverHeaders;
    uint32_t coreInterface;
    uint8_t  fwVersion[4];
    uint32_t gcidRevision;
    uint8_t  safertosMajor;
    uint8_t  safertosMinor;
    uint8_t  pad[2];
};
static_assert(sizeof(DceAdminFwVersionInfo) == 28U, "DceAdminFwVersionInfo ABI mismatch");

struct DceAdminIpcCreateArgs {
    uint32_t type;
    uint32_t pad0;
    uint64_t rdIova; // DCE reads from CCPLEX txIova
    uint64_t wrIova; // DCE writes to CCPLEX rxIova
    uint32_t fsize;
    uint32_t nFrames;
};
static_assert(sizeof(DceAdminIpcCreateArgs) == 32U, "DceAdminIpcCreateArgs ABI mismatch");

struct DceAdminIpcCmd {
    uint32_t cmd;
    uint32_t pad0;
    union {
        uint32_t version;
        uint32_t echoData;
        DceAdminLogArgs log;
        DceAdminIpcCreateArgs ipcCreate;
        uint8_t raw[48]; // Matches sizeof(struct dce_admin_log_args) == 48 -> total 56 B
    } args;
};
static_assert(offsetof(DceAdminIpcCmd, args) == 8U, "DceAdminIpcCmd args offset must be 8");
static_assert(sizeof(DceAdminIpcCmd) == 56U, "DceAdminIpcCmd must match sizeof(dce_admin_ipc_cmd) == 56");

struct DceAdminIpcResp {
    uint32_t error;
    uint32_t pad0;
    union {
        uint32_t version;
        uint32_t echoData;
        DceAdminLogArgs log;
        DceAdminFwVersionInfo fwVersion;
        uint8_t raw[120];
    } args;
};
static_assert(offsetof(DceAdminIpcResp, args) == 8U, "DceAdminIpcResp args offset must be 8");

// ---------------------------------------------------------------------------
// DCE RM RPC Wire Protocol (g_rpc-message-header.h, g_rpc-structures.h)
// ---------------------------------------------------------------------------
static constexpr uint32_t kRpcHeaderVersionV30     = 0x03000000U; // MAJOR=3, MINOR=0
static constexpr uint32_t kRpcSignatureValid       = 0x43505256U; // 'VPRC'
static constexpr uint32_t kRpcResultPending        = 0xFFFFFFFFU;

static constexpr uint32_t kRpcFnFree               = 10U;
static constexpr uint32_t kRpcFnGspRmControl       = 76U;
static constexpr uint32_t kRpcFnGspRmAlloc         = 103U;
static constexpr uint32_t kRpcFnDceRmInit          = 168U;

static constexpr uint32_t kRpcEvtPostEvent         = 0x1003U;
static constexpr uint32_t kRpcEvtRgLineIntr        = 0x1007U;
static constexpr uint32_t kRpcEvtDisplayModeset    = 0x1011U;

// RM Display Classes & Controls for Stage 1 VBlank + Stage 2 Flip/Cursor
static constexpr uint32_t kNvClassRoot             = 0x0000U; // NV01_ROOT
static constexpr uint32_t kNvClassDevice0          = 0x0080U;
static constexpr uint32_t kNvClassSubdevice0       = 0x2080U;
static constexpr uint32_t kNvClassDispCommon       = 0x0073U;
static constexpr uint32_t kNvClassRgLineCallback   = 0x0092U;
static constexpr uint32_t kNvClassDispC670         = 0xC670U;
static constexpr uint32_t kNvClassCursC67A         = 0xC67AU;
static constexpr uint32_t kNvClassWinImmC67B       = 0xC67BU;
static constexpr uint32_t kNvClassCoreC67D         = 0xC67DU;
static constexpr uint32_t kNvClassWinC67E          = 0xC67EU;

static constexpr uint32_t kCtrlDispGetScanline           = 0x00730104U;
static constexpr uint32_t kCtrlDispGetValidHeadWinAssign = 0x007302ADU;
static constexpr uint32_t kCtrlGpuGetClasslistV2         = 0x00800292U;
static constexpr uint32_t kCtrlDispGetStaticInfo         = 0x20800A01U;
static constexpr uint32_t kCtrlDispWriteInstMem          = 0x20800A49U;
static constexpr uint32_t kCtrlDispSetupRgLineIntr       = 0x20800A4DU;
static constexpr uint32_t kCtrlDispSetImpInitInfo        = 0x20800A54U;
static constexpr uint32_t kCtrlDispChannelPushbuf        = 0x20800A58U;
static constexpr uint32_t kCtrlDispGetChannelInfo        = 0xC3700104U;
static constexpr uint8_t  kNv0073FlexibleWinAssign       = 0xFFU;

// Tegra234 NVDisplay address-space / pushbuffer aperture constants (g_mem_desc_nvoc.h, g_kern_disp_nvoc.h)
static constexpr uint32_t kAddrSpaceSysmem         = 1U; // ADDR_SYSMEM
static constexpr uint32_t kMemAttrCached           = 0U; // NV_MEMORY_CACHED
static constexpr uint32_t kPbTargetIova            = 0U; // PBTARGETAPERTURE::IOVA
static constexpr uint32_t kPbTargetPhysNvm         = 1U; // PBTARGETAPERTURE::PHYS_NVM
static constexpr uint32_t kPbSize4Kb               = 0U; // ChannelPBSize::PB_SIZE_4KB
static constexpr uint32_t kDispChnNumCore          = 0U;
static constexpr uint32_t kDispChnNumWin0          = 1U; // NV_PDISP_CHN_NUM_WIN(0)
static constexpr inline uint32_t dispChnNumWin(uint32_t w)    { return 1U + w; }  // NV_PDISP_CHN_NUM_WIN(w)
static constexpr inline uint32_t dispChnNumWinImm(uint32_t w) { return 33U + w; } // NV_PDISP_CHN_NUM_WINIM(w)
static constexpr uint32_t kDispChnNumCurs0         = 73U;// NV_PDISP_CHN_NUM_CURS(0)

struct RpcMessageHeader {
    uint32_t headerVersion;
    uint32_t signature;
    uint32_t length;
    uint32_t function;
    uint32_t rpcResult;
    uint32_t rpcResultPrivate;
    uint32_t sequence;
    uint32_t spare;
};
static_assert(sizeof(RpcMessageHeader) == 32U, "RpcMessageHeader must be 32 bytes");

struct RpcDceRmInitPayload {
    uint8_t  bInit;
    uint8_t  pad[3];
    uint32_t hInternalClient;
    uint32_t maxDispClkRateDisppll;
    uint32_t maxDispClkRateSppllClkouta;
    uint32_t maxHubClkRateSppllClkoutb;
    uint8_t  bFromResume;
    uint8_t  pad2[3];
};
static_assert(sizeof(RpcDceRmInitPayload) == 24U, "RpcDceRmInitPayload ABI mismatch");

struct RpcGspRmAllocHeader {
    uint32_t hClient;
    uint32_t hParent;
    uint32_t hObject;
    uint32_t hClass;
    uint32_t status;
    uint32_t paramsSize;
    uint32_t flags;
    uint32_t reserved;
};
static_assert(sizeof(RpcGspRmAllocHeader) == 32U, "RpcGspRmAllocHeader ABI mismatch");

struct RpcGspRmControlHeader {
    uint32_t hClient;
    uint32_t hObject;
    uint32_t cmd;
    uint32_t status;
    uint32_t paramsSize;
    uint32_t rmapiRpcFlags;
    uint32_t rmctrlFlags;
    uint32_t rmctrlAccessRight;
    uint64_t reserved0;
};
static_assert(sizeof(RpcGspRmControlHeader) == 40U, "RpcGspRmControlHeader ABI mismatch");

struct Nv0080AllocParams {
    uint32_t deviceId;
    uint32_t hClientShare;
    uint32_t hTargetClient;
    uint32_t hTargetDevice;
    uint32_t flags;
    uint32_t pad0;
    uint64_t vaSpaceSize;
    uint64_t vaStartInternal;
    uint64_t vaLimitInternal;
    uint32_t vaMode;
    uint32_t pad1;
};
static_assert(sizeof(Nv0080AllocParams) == 56U, "Nv0080AllocParams ABI mismatch");

struct Nv2080AllocParams {
    uint32_t subDeviceId;
};
static_assert(sizeof(Nv2080AllocParams) == 4U, "Nv2080AllocParams ABI mismatch");

struct Nv2080DispStaticInfoParams {
    uint32_t feHwSysCap;
    uint32_t windowPresentMask;
    uint8_t  bFbRemapperEnabled;
    uint8_t  pad0[3];
    uint32_t numHeads;
    uint32_t i2cPort;
    uint32_t internalDispActiveMask;
    uint32_t embeddedDisplayPortMask;
    uint8_t  bExternalMuxSupported;
    uint8_t  bInternalMuxSupported;
    uint8_t  pad1[2];
    uint32_t numDispChannels;
};
static_assert(sizeof(Nv2080DispStaticInfoParams) == 36U, "Nv2080DispStaticInfoParams ABI mismatch");

struct Nv2080DispSetupRgLineIntrParams {
    uint32_t head;
    uint32_t rgLineNum;
    uint32_t intrLine;
    uint8_t  bEnable;
    uint8_t  pad[3];
};
static_assert(sizeof(Nv2080DispSetupRgLineIntrParams) == 16U, "Nv2080DispSetupRgLineIntrParams ABI mismatch");

struct Nv0092RgLineAllocParams {
    uint32_t subDeviceInstance;
    uint32_t head;
    uint32_t rgLineNum;
    uint32_t pad0;
    uint64_t pCallbkFn;
    uint64_t pCallbkParams;
};
static_assert(sizeof(Nv0092RgLineAllocParams) == 32U, "Nv0092RgLineAllocParams ABI mismatch");

struct Nv0073GetScanlineParams {
    uint32_t subDeviceInstance;
    uint32_t head;
    uint32_t currentScanline;
    uint8_t  bStereoEyeSupported;
    uint8_t  pad[3];
    uint32_t stereoEye;
};
static_assert(sizeof(Nv0073GetScanlineParams) == 20U, "Nv0073GetScanlineParams ABI mismatch");

// NV0073_CTRL_SPECIFIC_GET_VALID_HEAD_WINDOW_ASSIGNMENT_PARAMS (ctrl0073specific.h:3029)
struct Nv0073GetValidHeadWinAssignParams {
    uint32_t subDeviceInstance;
    uint8_t  windowHeadMask[32];
};
static_assert(sizeof(Nv0073GetValidHeadWinAssignParams) == 36U, "Nv0073GetValidHeadWinAssignParams ABI mismatch");

// NV2080_CTRL_INTERNAL_DISPLAY_SET_IMP_INIT_INFO_PARAMS (nvimpshared.h:48-93, ctrl2080internal.h:1138)
struct TegraDramClkInstance {
    uint32_t dramClkFreqKhz;
    uint32_t mchubClkKhz;
    uint32_t mcClkKhz;
    uint32_t maxIsoBwKbps;
    uint32_t switchLatencyNs;
};
static_assert(sizeof(TegraDramClkInstance) == 20U, "TegraDramClkInstance ABI mismatch");

struct Nv2080DispSetImpInitInfoParams {
    uint32_t             maxIsoBwKbps;
    uint32_t             numDramChannels;
    uint32_t             numDramClkEntries;
    TegraDramClkInstance dramClkInstance[24];
};
static_assert(sizeof(Nv2080DispSetImpInitInfoParams) == 492U, "Nv2080DispSetImpInitInfoParams ABI mismatch");

// Stage 2 DCE RM Display Instance Memory & Channel Pushbuffer RPC parameter structs
// (exact layouts verified against ctrl2080internal.h & nvos.h)
struct Nv2080DispWriteInstMemParams {
    uint64_t instMemPhysAddr;
    uint64_t instMemSize;
    uint32_t instMemAddrSpace;
    uint32_t instMemCpuCacheAttr;
};
static_assert(sizeof(Nv2080DispWriteInstMemParams) == 24U, "Nv2080DispWriteInstMemParams ABI mismatch");

struct Nv2080DispChannelPushbufferParams {
    uint32_t addressSpace;
    uint32_t pad0;
    uint64_t physicalAddr;
    uint64_t limit;
    uint32_t cacheSnoop;
    uint32_t hclass;
    uint32_t channelInstance;
    uint8_t  valid;
    uint8_t  pad1[3];
    uint32_t pbTargetAperture;
    uint32_t channelPBSize;
    uint32_t subDeviceId;
    uint32_t pad2;
};
static_assert(sizeof(Nv2080DispChannelPushbufferParams) == 56U, "Nv2080DispChannelPushbufferParams ABI mismatch");

struct Nv50VaioChannelDmaAllocParams {
    uint32_t channelInstance;
    uint32_t hObjectBuffer;
    uint32_t hObjectNotify;
    uint32_t offset;
    uint64_t pControl;
    uint32_t flags;
    uint32_t channelPBSize;
    uint32_t subDeviceId;
    uint32_t pad0;
};
static_assert(sizeof(Nv50VaioChannelDmaAllocParams) == 40U, "Nv50VaioChannelDmaAllocParams ABI mismatch");

struct Nv50VaioChannelPioAllocParams {
    uint32_t channelInstance;
    uint32_t hObjectNotify;
    uint64_t pControl;
};
static_assert(sizeof(Nv50VaioChannelPioAllocParams) == 16U, "Nv50VaioChannelPioAllocParams ABI mismatch");

// NVC370_CTRL_CMD_GET_CHANNEL_INFO_PARAMS (ctrlc370base.h + ctrlc370chnc.h:295)
// Routed to DCE R5 Physical RM on hDisplay (NVC670_DISPLAY), where DCE R5 reads
// NV_PDISP_FE_CHNSTATUS_CORE (0x610630) / NV_PDISP_FE_CHNSTATUS_WIN(i) (0x610664+i*4)
// safely without touching Tegra234's < 0x30000 CCPLEX CBB firewall.
struct NvC370GetChannelInfoParams {
    uint32_t subdeviceIndex;
    uint32_t channelClass;
    uint32_t channelInstance;
    uint8_t  isChannelInDebugMode;
    uint8_t  pad0[3];
    uint32_t channelState;
};
static_assert(sizeof(NvC370GetChannelInfoParams) == 20U, "NvC370GetChannelInfoParams ABI mismatch");

// ---------------------------------------------------------------------------
// Tegra234 NVDisplay Instance Memory (DISP_INST_MEM: 64 KiB in CCPLEX DRAM)
// Exact hardware layout from disp/v03_00/dev_disp.h & disp_inst_mem_0300.c:
//   0x0000..0x1FFF: 1024-entry hash table (8 bytes/entry: handle + context)
//   0x2000..0xFFFF: ContextDMA object descriptors (32-byte aligned, 20 bytes used)
// ---------------------------------------------------------------------------
static constexpr uint32_t kDispInstMemBytes       = 65536U;
static constexpr uint32_t kDispHashEntries        = 1024U; // 0x2000 / 8
static constexpr uint32_t kDispHashTableBytes     = 8192U;
static constexpr uint32_t kDispObjMemBase         = 0x2000U;
static constexpr uint32_t kDispCtxDmaStrideBytes  = 32U;   // 32-byte aligned slots

// NV_DMA_* descriptor bits (disp/v03_00/dev_disp.h)
static constexpr uint32_t kNvDmaTargetPhysNvm     = 1U;          // NV_DMA_TARGET_NODE_PHYSICAL_NVM
static constexpr uint32_t kNvDmaAccessReadOnly    = (0U << 2);   // NV_DMA_ACCESS_READ_ONLY
static constexpr uint32_t kNvDmaAccessReadWrite   = (1U << 2);   // NV_DMA_ACCESS_READ_AND_WRITE
static constexpr uint32_t kNvDmaKindPitch         = (0U << 20);  // NV_DMA_KIND_PITCH
static constexpr uint32_t kNvDmaKindBlockLinear   = (1U << 20);  // NV_DMA_KIND_BLOCKLINEAR

static inline uint32_t dispInstMemHash(uint32_t hClient, uint32_t hCtxDma, uint32_t dispChnNum) {
    return ((hCtxDma >> 0)  & 0x3FFU) ^
           ((hCtxDma >> 10) & 0x3FFU) ^
           ((hCtxDma >> 20) & 0x3FFU) ^
           (((hClient & 0xFFU) << 2) | (hCtxDma >> 30)) ^
           (((dispChnNum & 0xFU) << 6) | ((hClient >> 8) & 0x3FU)) ^
           ((dispChnNum >> 4) & 0x7U);
}

static inline uint32_t dispInstMemHashContext(uint32_t hClient, uint32_t instOffsetBytes, uint32_t dispChnNum) {
    const uint32_t inst32 = (instOffsetBytes >> 5) & 0x7FFU;
    return (hClient & 0x3FFFU) | (inst32 << 14) | ((dispChnNum & 0x7FU) << 25);
}

static inline bool dispInstMemWriteCtxDma(uint8_t *instMem, uint32_t instOffsetBytes,
                                          uint64_t physBase, uint64_t sizeBytes,
                                          bool blockLinear = false, bool readWrite = false) {
    if (!instMem || instOffsetBytes < kDispObjMemBase ||
        (instOffsetBytes & 31U) != 0U || instOffsetBytes + kDispCtxDmaStrideBytes > kDispInstMemBytes ||
        sizeBytes == 0U) {
        return false;
    }
    const uint32_t flags = kNvDmaTargetPhysNvm |
                           (readWrite ? kNvDmaAccessReadWrite : kNvDmaAccessReadOnly) |
                           (blockLinear ? kNvDmaKindBlockLinear : kNvDmaKindPitch);
    const uint64_t base256  = physBase >> 8;
    const uint64_t limit256 = (physBase + sizeBytes - 1ULL) >> 8;
    uint32_t words[8] = {};
    words[0] = flags;
    words[1] = static_cast<uint32_t>(base256 & 0xFFFFFFFFULL);
    words[2] = static_cast<uint32_t>((base256 >> 32) & 0x7FU);
    words[3] = static_cast<uint32_t>(limit256 & 0xFFFFFFFFULL);
    words[4] = static_cast<uint32_t>((limit256 >> 32) & 0x7FU);
    __builtin_memcpy(instMem + instOffsetBytes, words, sizeof(words));
    return true;
}

static inline bool dispInstMemBindHash(uint8_t *instMem, uint32_t hClient, uint32_t hCtxDma,
                                       uint32_t instOffsetBytes, uint32_t dispChnNum,
                                       uint32_t *outSlot = nullptr) {
    if (!instMem || instOffsetBytes < kDispObjMemBase || (instOffsetBytes & 31U) != 0U) return false;
    const uint32_t start = dispInstMemHash(hClient, hCtxDma, dispChnNum) & (kDispHashEntries - 1U);
    const uint32_t ctxWord = dispInstMemHashContext(hClient, instOffsetBytes, dispChnNum);
    constexpr uint32_t kHashKeyMask = 0xFE003FFFU; // [31:25]=dispChnNum, [13:0]=hClient
    for (uint32_t i = 0U; i < kDispHashEntries; ++i) {
        const uint32_t slot = (start + i) & (kDispHashEntries - 1U);
        uint32_t cur[2] = {};
        __builtin_memcpy(cur, instMem + slot * 8U, 8U);
        const bool sameBinding = (cur[0] == hCtxDma) && (((cur[1] ^ ctxWord) & kHashKeyMask) == 0U);
        if (cur[0] == 0U || sameBinding) {
            cur[0] = hCtxDma;
            cur[1] = ctxWord;
            __builtin_memcpy(instMem + slot * 8U, cur, 8U);
            if (outSlot) *outSlot = slot;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// NVC67E Window DMA Pushbuffer Encoder (exact nvkms-dma.h / nvkms-dma.c ABI)
// ---------------------------------------------------------------------------
static constexpr uint32_t kNvc67eUpdate            = 0x0200U;
static constexpr uint32_t kNvc67eGetLine           = 0x0208U;
static constexpr uint32_t kNvc67eSetSemControl     = 0x020CU;
static constexpr uint32_t kNvc67eSetCtxDmaSem      = 0x0218U;
static constexpr uint32_t kNvc67eSetCtxDmaNotif    = 0x021CU;
static constexpr uint32_t kNvc67eSetNotifControl   = 0x0220U;
static constexpr uint32_t kNvc67eSetSize           = 0x0224U;
static constexpr uint32_t kNvc67eSetStorage        = 0x0228U;
static constexpr uint32_t kNvc67eSetParams         = 0x022CU;
static constexpr uint32_t kNvc67eSetPlanarStorage0 = 0x0230U;
static constexpr uint32_t kNvc67eSetCtxDmaIso0     = 0x0240U;
static constexpr uint32_t kNvc67eSetOffset0        = 0x0260U;
static constexpr uint32_t kNvc67eSetPointIn0       = 0x0290U;
static constexpr uint32_t kNvc67eSetSizeIn         = 0x0298U;
static constexpr uint32_t kNvc67eSetSizeOut        = 0x02A4U;
static constexpr uint32_t kNvc67eSetInputScaler    = 0x02A8U;
static constexpr uint32_t kNvc67eSetCompControl    = 0x02ECU;
static constexpr uint32_t kNvc67eSetCompAlpha      = 0x02F0U;
static constexpr uint32_t kNvc67eSetCompFactor     = 0x02F4U;
static constexpr uint32_t kNvc67eSetPresentControl = 0x0308U;
static constexpr uint32_t kNvc67eSetAcqSemControl  = 0x0330U;
static constexpr uint32_t kNvc67eSetCtxDmaAcqSem   = 0x0338U;
static constexpr uint32_t kNvc67eSetTimestampLo    = 0x0348U;
static constexpr uint32_t kNvc67eSetTimestampHi    = 0x034CU;
static constexpr uint32_t kNvc67eSetInterlockFlags = 0x0370U;
static constexpr uint32_t kNvc67eSetWinInterlock   = 0x0374U;
static constexpr uint32_t kNvc67eSetCtxDmaIlut     = 0x0444U;
static constexpr uint32_t kNvc67eSetCtxDmaTmoLut   = 0x0528U;
static constexpr uint32_t kNvc67eFmtA8R8G8B8       = 0x00CFU;
static constexpr uint32_t kNvc67eFmtRf16Gf16Bf16Af16 = 0x00CAU;
static constexpr uint32_t kUdispDmaJumpZero        = 0x20000000U;

// NV_DISP_NOTIFIER__0 (4-word / 16-byte NVC67E hardware LOADV completion notifier, clc67d.h)
static constexpr uint32_t kNvDispNotifStatusShift    = 30U;
static constexpr uint32_t kNvDispNotifStatusMask     = 0x3U;
static constexpr uint32_t kNvDispNotifStatusNotBegun = 0U;
static constexpr uint32_t kNvDispNotifStatusBegun    = 1U;
static constexpr uint32_t kNvDispNotifStatusFinished = 2U;
static constexpr uint32_t kNvDispNotifCtrlModeWrite  = 0U;
static constexpr uint32_t kNvDispNotifCtrlOffShift   = 4U;

struct Nvc67eWinTemplate {
    uint32_t size       = (1080U << 16) | 1920U;
    uint32_t storage    = 0U;
    uint32_t params     = kNvc67eFmtA8R8G8B8;
    uint32_t pointIn    = 0U;
    uint32_t sizeIn     = (1080U << 16) | 1920U;
    uint32_t sizeOut    = (1080U << 16) | 1920U;
    uint32_t scaler     = 0U;
    uint32_t compCtl    = 0U;
    uint32_t compAlpha  = 0U;
    uint32_t compFactor = 0U;
};

struct Nvc67ePushbuffer {
    uint32_t *base = nullptr;
    uint32_t sizeBytes = 4096U;
    uint32_t maxOffsetBytes = 4096U - 64U; // leave tail headroom for JUMP(0)
    uint32_t putBytes = 0U;

    void init(void *bufVirt, uint32_t bytes = 4096U) {
        base = static_cast<uint32_t *>(bufVirt);
        sizeBytes = bytes;
        maxOffsetBytes = (bytes > 64U) ? (bytes - 64U) : 0U;
        putBytes = 0U;
        if (base && bytes > 0U) {
            __builtin_memset(base, 0, bytes);
        }
    }

    static constexpr uint32_t methodHeader(uint32_t methodByteOff, uint32_t count) {
        // NV_UDISP_DMA_OPCODE_METHOD(0) | METHOD_COUNT[27:18] | METHOD_OFFSET[15:2]
        return ((count & 0x3FFU) << 18) | (methodByteOff & 0xFFFCU);
    }

    bool ensureSpace(uint32_t dwordsNeeded, bool *wrapped = nullptr) {
        if (wrapped) *wrapped = false;
        if (!base || maxOffsetBytes < 64U) return false;
        if (putBytes + dwordsNeeded * 4U <= maxOffsetBytes) return true;
        // Emit hardware JUMP to offset 0 (nvkms-dma.c:140)
        base[putBytes >> 2] = kUdispDmaJumpZero;
        putBytes = 0U;
        if (wrapped) *wrapped = true;
        return (dwordsNeeded * 4U <= maxOffsetBytes);
    }

    void push1(uint32_t methodByteOff, uint32_t value) {
        base[putBytes >> 2] = methodHeader(methodByteOff, 1U);
        putBytes += 4U;
        base[putBytes >> 2] = value;
        putBytes += 4U;
    }

    void pushN(uint32_t methodByteOff, const uint32_t *values, uint32_t count) {
        if (!values || count == 0U) return;
        for (uint32_t i = 0U; i < count; ++i) {
            push1(methodByteOff + i * 4U, values[i]);
        }
    }

    // NVC67B Window Immediate channel: program screen destination (dx, dy) & UPDATE.
    bool encodeWinImmPointOut(int16_t dx, int16_t dy, bool interlockWithWin,
                              bool releaseElv = true, bool *wrapped = nullptr) {
        if (!ensureSpace(4U, wrapped)) return false;
        const uint32_t xy = static_cast<uint32_t>(static_cast<uint16_t>(dx)) |
                            (static_cast<uint32_t>(static_cast<uint16_t>(dy)) << 16);
        const uint32_t upd = (releaseElv ? orin_disp::kWinImmUpdateReleaseElv : 0U) |
                             (interlockWithWin ? orin_disp::kWinImmUpdateInterlockWin : 0U);
        push1(orin_disp::kWinImmMethSetPointOut0, xy);
        push1(orin_disp::kWinImmMethUpdate, upd);
        return true;
    }

    // Cleanly disable an unused NVC67E window (EvoFlipC3Common NULL surface path):
    // zeroes all 6 stereo/planar CTX_DMA_ISO & OFFSET registers so no ghost video remains.
    // Gates SET_SCAN_DIRECTION (0x33C) and SET_CONTEXT_DMA_TMO_LUT (0x528) on SoC FE_SW caps
    // so cut-down Orin windows without HV_FLIP or TMO_PRESENT never hit RESERVED_METHOD.
    bool encodeWindowDisable(uint32_t winInterlockMask = 0U,
                             uint32_t hNotifCtx = 0U, uint32_t notifOffset16B = 0U,
                             bool *wrapped = nullptr,
                             bool supportsHvFlip = false,
                             bool tmoPresent = false) {
        if (!ensureSpace(60U, wrapped)) return false;
        const uint32_t zeros6[6] = {};
        const uint32_t notifCtrl = hNotifCtx
            ? (((notifOffset16B & 0xFFU) << kNvDispNotifCtrlOffShift) | kNvDispNotifCtrlModeWrite)
            : 0U;
        if (supportsHvFlip) {
            push1(orin_disp::kWinMethSetScanDir, 0U);
        }
        push1(kNvc67eSetCtxDmaSem, 0U);
        push1(kNvc67eSetSemControl, 0U);
        push1(kNvc67eSetCtxDmaAcqSem, 0U);
        push1(kNvc67eSetAcqSemControl, 0U);
        push1(kNvc67eSetCtxDmaNotif, hNotifCtx);
        push1(kNvc67eSetNotifControl, notifCtrl);
        pushN(orin_disp::kWinMethSetCtxDmaIso0, zeros6, 6U);
        pushN(orin_disp::kWinMethSetOffset0, zeros6, 6U);
        if (tmoPresent) {
            push1(kNvc67eSetCtxDmaTmoLut, 0U);
            push1(orin_disp::kWinMethSetOffsetTmoLut, 0U);
        }
        push1(kNvc67eSetInterlockFlags, 0U);
        push1(kNvc67eSetWinInterlock, winInterlockMask);
        push1(kNvc67eUpdate, orin_disp::kWinUpdateReleaseElv);
        return true;
    }

    // Seed win0 ASSY state from UEFI's live ARMED geometry/composition registers
    // (RM_ALLOC(NVC67E_WIN0) zeroes ASSY, so FE rejects non-NULL CTX_DMA_ISO if
    // SET_SIZE / SET_SIZE_IN / SET_SIZE_OUT are 0).
    bool encodeFullFlip(uint32_t hCtxDma, uint32_t strideBytes, bool nonTearing,
                        const Nvc67eWinTemplate &tpl, bool releaseElv = true,
                        bool *wrapped = nullptr,
                        uint32_t hNotifCtx = 0U, uint32_t notifOffset16B = 0U,
                        uint32_t minPresentInterval = 1U) {
        if ((strideBytes & 63U) != 0U || strideBytes == 0U || (strideBytes >> 6) > 0x1FFFU) {
            return false;
        }
        if (!ensureSpace(54U, wrapped)) return false;
        const uint32_t mpi = nonTearing ? (minPresentInterval & 0xFU) : 0U;
        const uint32_t presentCtrl = mpi | ((nonTearing ? 0U : 1U) << 4);
        const uint32_t notifCtrl = hNotifCtx
            ? (((notifOffset16B & 0xFFU) << kNvDispNotifCtrlOffShift) | kNvDispNotifCtrlModeWrite)
            : 0U;
        push1(kNvc67eSetCtxDmaSem, 0U);
        push1(kNvc67eSetSemControl, 0U);
        push1(kNvc67eSetCtxDmaNotif, hNotifCtx);
        push1(kNvc67eSetNotifControl, notifCtrl);
        push1(kNvc67eSetCtxDmaAcqSem, 0U);
        push1(kNvc67eSetAcqSemControl, 0U);
        push1(kNvc67eSetCtxDmaIlut, 0U);
        push1(kNvc67eSetCtxDmaTmoLut, 0U);
        push1(kNvc67eSetSize, tpl.size);
        push1(kNvc67eSetStorage, tpl.storage);
        push1(kNvc67eSetParams, tpl.params);
        push1(kNvc67eSetPlanarStorage0, (strideBytes >> 6) & 0x1FFFU);
        push1(kNvc67eSetPointIn0, tpl.pointIn);
        push1(kNvc67eSetSizeIn, tpl.sizeIn);
        push1(kNvc67eSetSizeOut, tpl.sizeOut);
        push1(kNvc67eSetInputScaler, tpl.scaler);
        push1(kNvc67eSetCompControl, tpl.compCtl);
        push1(kNvc67eSetCompAlpha, tpl.compAlpha);
        push1(kNvc67eSetCompFactor, tpl.compFactor);
        push1(kNvc67eSetTimestampLo, 0U);
        push1(kNvc67eSetTimestampHi, 0U);
        push1(kNvc67eSetPresentControl, presentCtrl);
        push1(kNvc67eSetCtxDmaIso0, hCtxDma);
        push1(kNvc67eSetOffset0, 0U);
        push1(kNvc67eSetInterlockFlags, 0U);
        push1(kNvc67eSetWinInterlock, 0U);
        push1(kNvc67eUpdate, releaseElv ? 1U : 0U);
        return true;
    }

    // Fast flip after ASSY geometry is already seeded (8 methods = 64 B, or 10 methods = 80 B with notifier).
    bool encodeFlip(uint32_t hCtxDma, uint32_t strideBytes, bool nonTearing,
                    uint32_t format = kNvc67eFmtA8R8G8B8, bool releaseElv = true,
                    bool *wrapped = nullptr,
                    uint32_t hNotifCtx = 0U, uint32_t notifOffset16B = 0U,
                    uint32_t minPresentInterval = 1U) {
        if ((strideBytes & 63U) != 0U || strideBytes == 0U || (strideBytes >> 6) > 0x1FFFU) {
            return false;
        }
        const uint32_t dwords = hNotifCtx ? 20U : 16U;
        if (!ensureSpace(dwords, wrapped)) return false;
        const uint32_t mpi = nonTearing ? (minPresentInterval & 0xFU) : 0U;
        const uint32_t presentCtrl = mpi | ((nonTearing ? 0U : 1U) << 4);
        push1(kNvc67eSetPresentControl, presentCtrl);
        push1(kNvc67eSetParams, format & 0xFFU);
        push1(kNvc67eSetPlanarStorage0, (strideBytes >> 6) & 0x1FFFU);
        push1(kNvc67eSetCtxDmaIso0, hCtxDma);
        push1(kNvc67eSetOffset0, 0U);
        push1(kNvc67eSetInterlockFlags, 0U);
        push1(kNvc67eSetWinInterlock, 0U);
        if (hNotifCtx) {
            const uint32_t notifCtrl = ((notifOffset16B & 0xFFU) << kNvDispNotifCtrlOffShift) |
                                       kNvDispNotifCtrlModeWrite;
            push1(kNvc67eSetCtxDmaNotif, hNotifCtx);
            push1(kNvc67eSetNotifControl, notifCtrl);
        }
        push1(kNvc67eUpdate, releaseElv ? 1U : 0U);
        return true;
    }
};

// Phase 4: Complete NVC67E Multi-Layer / YUV (NV12/P010) / Scaled / Alpha Window Encoder
struct Nvc67eMultiWinConfig {
    uint32_t winIdx             = 0U;
    uint32_t hCtxDmaIso         = 0U;
    bool     isYuv420           = false; // NV12 or P010 dual-plane semi-planar
    bool     tenBit             = false; // P010 or l10r
    bool     fullRange          = false;
    bool     isFp16             = false; // RGhA (ILUT disabled)
    bool     usePqIlut          = false; // SMPTE ST 2084 PQ HDR10 EOTF ILUT
    bool     opaqueBlend        = true;  // true=OPAQUE (base/YUV), false=PREMULT_ALPHA (upper UI/cursor)
    bool     useTaps5           = false; // true=5-tap (>2x downscale), false=2-tap
    bool     enableScalingCsc   = false; // true when sizeIn != sizeOut & window has CSC0/1 LUTs
    uint16_t yuvMatrix          = 709U;  // 601, 709, or 2020
    uint32_t params             = kNvc67eFmtA8R8G8B8; // e.g. kWinParamsNv12 / kWinParamsP010 / kWinFmt*
    uint32_t surfWidth          = 1920U;
    uint32_t surfHeight         = 1080U;
    uint32_t sx                 = 0U;
    uint32_t sy                 = 0U;
    uint32_t sw                 = 1920U;
    uint32_t sh                 = 1080U;
    uint32_t dw                 = 1920U;
    uint32_t dh                 = 1080U;
    uint32_t pitch0Bytes        = 7680U; // RGB stride or Y pitch (64B aligned)
    uint32_t pitch1Bytes        = 0U;    // UV pitch for NV12/P010 (64B aligned)
    uint32_t offset0Bytes       = 0U;    // RGB/Y byte offset (256B aligned)
    uint32_t offset1Bytes       = 0U;    // UV byte offset (256B aligned -> written to ISO(2)/OFFSET(2)!)
    uint32_t hIlutCtx           = 0U;    // Identity SDR ILUT or PQ EOTF ILUT handle (0 for FP16)
    uint32_t hNotifCtx          = 0U;
    uint32_t notifOffset16B     = 0U;
    uint32_t minPresentInterval = 1U;
    bool     nonTearing         = true;
    bool     interlockWithCore  = false;
    bool     interlockWithImm   = false;
    uint32_t winInterlockMask   = 0U;
    // Per-SoC / per-window FE_SW hardware capability gates (nvkms-evo3.c:688, 971, 1012, 1174):
    bool     supportsHvFlip     = false; // NVC673_IHUB_COMMON_CAPC_SUPPORT_HOR_VER_FLIP
    bool     csc0Present        = true;  // NVC673_PRECOMP_WIN_PIPE_HDR_CAPA CSC00 & CSC01
    bool     cscLutsPresent     = true;  // NVC673_PRECOMP_WIN_PIPE_HDR_CAPA CSC0LUT & CSC1LUT
    bool     csc10Present       = true;  // NVC673_PRECOMP_WIN_PIPE_HDR_CAPA CSC10
    bool     csc11Present       = true;  // NVC673_PRECOMP_WIN_PIPE_HDR_CAPA CSC11
    bool     tmoPresent         = false; // NVC673_PRECOMP_WIN_PIPE_HDR_CAPA TMO_PRESENT
};

static inline bool encodeNvc67eMultiLayerWindow(Nvc67ePushbuffer &pb,
                                                const Nvc67eMultiWinConfig &c,
                                                bool *wrapped = nullptr) {
    using namespace orin_disp;
    if (!c.hCtxDmaIso || !c.surfWidth || !c.surfHeight || !c.sw || !c.sh || !c.dw || !c.dh ||
        c.surfWidth > 16384U || c.surfHeight > 16384U ||
        c.sx + c.sw > c.surfWidth || c.sy + c.sh > c.surfHeight) {
        return false;
    }
    if ((c.pitch0Bytes & 63U) != 0U || c.pitch0Bytes == 0U || (c.pitch0Bytes >> 6) > 0x1FFFU ||
        (c.offset0Bytes & 0xFFU) != 0U) {
        return false;
    }
    if (c.isYuv420) {
        if (((c.sx | c.sy | c.sw | c.sh | c.surfWidth | c.surfHeight) & 1U) != 0U ||
            (c.pitch1Bytes & 63U) != 0U || c.pitch1Bytes == 0U || (c.pitch1Bytes >> 6) > 0x1FFFU ||
            (c.offset1Bytes & 0xFFU) != 0U) {
            return false;
        }
    }
    if (!c.isFp16 && c.hIlutCtx == 0U) {
        return false;
    }
    // Worst-case packet with all 4 CSC matrices enabled via push1 pairs is 252 dwords (1008 bytes).
    if (!pb.ensureSpace(260U, wrapped)) return false;

    const uint32_t mpi = c.nonTearing ? (c.minPresentInterval & 0xFU) : 0U;
    const uint32_t presentCtrl = mpi | ((c.nonTearing ? 0U : 1U) << 4);
    const uint32_t notifCtrl = c.hNotifCtx
        ? (((c.notifOffset16B & 0xFFU) << kNvDispNotifCtrlOffShift) | kNvDispNotifCtrlModeWrite)
        : 0U;

    // 1. Scan direction (strictly gated on IHUB_COMMON_CAPC_SUPPORT_HOR_VER_FLIP), semaphores & notifier
    if (c.supportsHvFlip) {
        pb.push1(kWinMethSetScanDir, 0U);
    }
    pb.push1(kNvc67eSetCtxDmaSem, 0U);
    pb.push1(kNvc67eSetSemControl, 0U);
    pb.push1(kNvc67eSetCtxDmaAcqSem, 0U);
    pb.push1(kNvc67eSetAcqSemControl, 0U);
    pb.push1(kNvc67eSetCtxDmaNotif, c.hNotifCtx);
    pb.push1(kNvc67eSetNotifControl, notifCtrl);
    pb.push1(kNvc67eSetPresentControl, presentCtrl);

    // 2. Surface dimensions, pitch layout & format (with SWAP_UV bit 19 for NV12/P010)
    const uint32_t sizeStorageParams[3] = {
        (c.surfWidth & 0xFFFFU) | ((c.surfHeight & 0xFFFFU) << 16),
        0U, // pitch linear
        c.params,
    };
    pb.pushN(kWinMethSetSize, sizeStorageParams, 3U);

    // 3. Planar storage & dual-plane stereo ContextDMA / Offset indexing:
    //    Plane 0 (RGB or Y): PLANAR_STORAGE(0), CTX_DMA_ISO(0), OFFSET(0)
    //    Plane 1 (UV):       PLANAR_STORAGE(1), CTX_DMA_ISO(2), OFFSET(2) (eye=0 + (plane=1 << 1) = 2!)
    const uint32_t planarStor[3] = {
        (c.pitch0Bytes >> 6) & 0x1FFFU,
        c.isYuv420 ? ((c.pitch1Bytes >> 6) & 0x1FFFU) : 0U,
        0U,
    };
    const uint32_t isoCtx[6] = {
        c.hCtxDmaIso,
        0U,
        c.isYuv420 ? c.hCtxDmaIso : 0U,
        0U,
        0U,
        0U,
    };
    const uint32_t isoOff[6] = {
        c.offset0Bytes >> 8,
        0U,
        c.isYuv420 ? (c.offset1Bytes >> 8) : 0U,
        0U,
        0U,
        0U,
    };
    pb.pushN(kWinMethSetPlanarStor0, planarStor, 3U);
    pb.pushN(kWinMethSetCtxDmaIso0, isoCtx, 6U);
    pb.pushN(kWinMethSetOffset0, isoOff, 6U);

    // 4. Source crop & output viewport (screen destination (dx, dy) is on NVC67B winImm!)
    const uint32_t ptInVal = (c.sx & 0xFFFFU) | ((c.sy & 0xFFFFU) << 16);
    const uint32_t ptInBoth[2] = {ptInVal, ptInVal};
    pb.pushN(kWinMethSetPointIn0, ptInBoth, 2U);
    pb.push1(kWinMethSetSizeIn, (c.sw & 0xFFFFU) | ((c.sh & 0xFFFFU) << 16));
    const uint32_t sizeOutAndScaler[2] = {
        (c.dw & 0xFFFFU) | ((c.dh & 0xFFFFU) << 16),
        c.useTaps5 ? kWinScalerTaps5HV : kWinScalerTaps2HV,
    };
    pb.pushN(kWinMethSetSizeOut, sizeOutAndScaler, 2U);

    // 5. Precomp FMT 3x4 S5.16 matrix (Identity for RGB, BT.601/709/2020 Limited/Full for YUV)
    const CscMatrix3x4 &fmt = c.isYuv420
        ? selectYuvFmtMatrix(c.yuvMatrix, c.tenBit, c.fullRange)
        : kCscIdentity;
    pb.pushN(kWinMethSetFmtCoeffC00, fmt.coeff, 12U);

    // 6. Precomp Input LUT (Identity FP16 for SDR, Segmented EotfPQ512 for HDR10 PQ, disabled for FP16)
    if (c.isFp16) {
        pb.push1(kWinMethSetCtxDmaIlut, 0U);
        pb.push1(kWinMethSetOffsetIlut, 0U);
    } else {
        const uint32_t ilutWords[3] = {
            c.usePqIlut ? kIlutCtrlSegmentedPq512 : kLutCtrlDirect10Identity,
            c.hIlutCtx,
            0U,
        };
        pb.pushN(kWinMethSetIlutControl, ilutWords, 3U);
    }

    // 7. Precomp TMO LUT & CSC0/CSC1 blocks (strictly gated on PRECOMP_WIN_PIPE_HDR_CAPA presence
    //    per nvkms-evo3.c:688, 971, 1012, 1174-1192 so cut-down SoC windows never hit RESERVED_METHOD!)
    if (c.tmoPresent) {
        pb.push1(kWinMethSetCtxDmaTmoLut, 0U);
        pb.push1(kWinMethSetOffsetTmoLut, 0U);
    }
    if (c.enableScalingCsc && c.csc0Present && c.cscLutsPresent && c.csc10Present && c.csc11Present) {
        const CscMatrix3x4 &csc00 = (c.isYuv420 && c.yuvMatrix == 2020U)
            ? kCscRec2020RgbToLms : kCscRec709RgbToLms;
        pb.push1(kWinMethSetCsc00Control, 1U);
        pb.pushN(kWinMethSetCsc00Coeff, csc00.coeff, 12U);
        pb.push1(kWinMethSetCsc0LutCtrl, kWinCscLutEnableInterp);
        pb.push1(kWinMethSetCsc01Control, 1U);
        pb.pushN(kWinMethSetCsc01Coeff, kCscLmsToIctcp.coeff, 12U);
        pb.push1(kWinMethSetCsc10Control, 1U);
        pb.pushN(kWinMethSetCsc10Coeff, kCscIctcpToLms.coeff, 12U);
        pb.push1(kWinMethSetCsc1LutCtrl, kWinCscLutEnableInterp);
        pb.push1(kWinMethSetCsc11Control, 1U);
        pb.pushN(kWinMethSetCsc11Coeff, kCscLmsToRec709Rgb.coeff, 12U);
    } else {
        if (c.csc0Present) {
            pb.push1(kWinMethSetCsc00Control, 0U);
            if (c.cscLutsPresent) pb.push1(kWinMethSetCsc0LutCtrl, 0U);
            pb.push1(kWinMethSetCsc01Control, 0U);
        }
        if (c.csc10Present) {
            pb.push1(kWinMethSetCsc10Control, 0U);
            if (c.cscLutsPresent) pb.push1(kWinMethSetCsc1LutCtrl, 0U);
        }
        if (c.csc11Present) {
            if (c.isYuv420 && c.yuvMatrix == 2020U) {
                pb.push1(kWinMethSetCsc11Control, 1U);
                pb.pushN(kWinMethSetCsc11Coeff, kCscRec2020ToRec709Rgb.coeff, 12U);
            } else {
                pb.push1(kWinMethSetCsc11Control, 0U);
            }
        }
    }

    // 8. Composition control: DEPTH = 40 - winIdx*10 (smaller depth = closer to viewer), BYPASS = DISABLE
    const uint32_t depth = (c.winIdx < 4U) ? (40U - c.winIdx * 10U) : 5U;
    const uint32_t compWords[3] = {
        (depth & 0xFFU) << 4,      // COLOR_KEY_SELECT=DISABLE(0), BYPASS=DISABLE(0)
        c.opaqueBlend ? 0U : 255U, // K1 = 0 for OPAQUE (nvkms-evo3.c:4691), 255 for PREMULT_ALPHA
        c.opaqueBlend ? kWinCompFactorOpaque : kWinCompFactorPremultAlpha,
    };
    pb.pushN(kWinMethSetCompControl, compWords, 3U);

    // 9. Timestamps, interlocks & UPDATE
    const uint32_t tsZero[2] = {0U, 0U};
    pb.pushN(kNvc67eSetTimestampLo, tsZero, 2U);
    pb.push1(kNvc67eSetInterlockFlags, c.interlockWithCore ? kWinInterlockWithCore : 0U);
    pb.push1(kNvc67eSetWinInterlock, c.winInterlockMask);
    const uint32_t updVal = kWinUpdateReleaseElv |
                            (c.interlockWithImm ? kWinUpdateInterlockWinImm : 0U);
    pb.push1(kNvc67eUpdate, updVal);
    return true;
}

// Phase 4 Step 1A: Decoupled NVC67D Core Window Assignment & Usage Bounds Setup.
// NVDisplay hardware forbids changing WINDOW_SET_CONTROL_OWNER in an update interlocked with
// any window channel (Error Code 37, nvkms-modeset.c:3787) AND requires OLUT/OCSC0 to remain
// disabled while win0 is still in COMPOSITION_CONTROL_BYPASS=ENABLE (nvkms-evo3.c:5039-5044).
// This step snapshots UEFI's live kUdispCoreArmed state (preserving exact SOR/DSI/Head raster
// timings), strips stale UEFI ContextDMAs, raises HEAD_USAGE_BOUNDS (OLUT_ALLOWED) and
// WINDOW_USAGE_BOUNDS (ILUT_ALLOWED + overlay formats/scaling) for all windows in activeWinMask,
// keeps OLUT=0 & OCSC0=0, attaches an optional Core completion notifier, and emits a
// non-interlocked NVC67D_UPDATE so DCE R5 completes SV1->SV3 cleanly before Step 1B.
static inline bool encodeNvc67dCoreWindowSetup(Nvc67ePushbuffer &corePb,
                                               const MmioOps &dispIo,
                                               uint32_t activeHead,
                                               uint32_t viewportWidth,
                                               uint32_t activeWinMask,
                                               uint32_t hwWinMask,
                                               const orin_disp::PrecompWinCaps *hwWinCaps,
                                               uint32_t hNotifCtx = 0U,
                                               uint32_t notifOff16B = 0U) {
    using namespace orin_disp;
    if (!dispIo.read32 || activeHead >= kMaxHeads || activeWinMask == 0U || (activeWinMask & ~0xFFU) != 0U) {
        return false;
    }
    if (!corePb.ensureSpace(768U)) return false;

    // 1. Configure Core completion notifier (NOTIFY_ENABLE bit 12 required on NVC67D!) & SET_CONTROL.
    const uint32_t notifCtrl = hNotifCtx
        ? (kCoreNotifCtrlNotifyEnable | ((notifOff16B & 0xFFU) << kCoreNotifCtrlOffShift) | kCoreNotifCtrlModeWrite)
        : 0U;
    corePb.push1(kCoreMethSetCtxDmaNotif, hNotifCtx);
    corePb.push1(kCoreMethSetNotifControl, notifCtrl);
    const uint32_t armCtrl = dispIo.read32(dispIo.ctx, kUdispCoreArmed + kCoreMethSetControl);
    if (armCtrl != 0U && armCtrl != 0xFFFFFFFFU) {
        corePb.push1(kCoreMethSetControl, armCtrl);
    }

    // 2. Replay non-zero SOR_SET_* (0x0300..0x03EC) and DSI_SET_* (0x0500..0x056C) verbatim from ARMED.
    for (uint32_t s = 0U; s < 8U; ++s) {
        for (uint32_t sub = 0U; sub <= 0x0CU; sub += 4U) {
            const uint32_t off = coreSorBase(s) + sub;
            const uint32_t v = dispIo.read32(dispIo.ctx, kUdispCoreArmed + off);
            if (v != 0U && v != 0xFFFFFFFFU) corePb.push1(off, v);
        }
    }
    for (uint32_t d = 0U; d < 4U; ++d) {
        for (uint32_t sub = 0U; sub <= 0x0CU; sub += 4U) {
            const uint32_t off = coreDsiBase(d) + sub;
            const uint32_t v = dispIo.read32(dispIo.ctx, kUdispCoreArmed + off);
            if (v != 0U && v != 0xFFFFFFFFU) corePb.push1(off, v);
        }
    }

    // 3. Replay non-zero valid per-head methods across heads 0..3, sanitizing unbound ContextDMAs.
    //    Keep OCSC0=0 and OLUT=0 here so win0's active BYPASS=ENABLE scanout remains 100% valid!
    for (uint32_t h = 0U; h < kMaxHeads; ++h) {
        const uint32_t hBase = coreHeadBase(h);
        for (uint32_t sub = 0U; sub <= 0x36CU; sub += 4U) {
            if (!isValidNvc67dHeadSubOffset(sub)) continue;
            if (isSanitizedZeroNvc67dHeadSubOffset(sub)) continue;
            uint32_t v = dispIo.read32(dispIo.ctx, kUdispCoreArmed + hBase + sub);
            if (v == 0U || v == 0xFFFFFFFFU) continue;
            if (sub == kCoreHeadCtrlCursorOff) {
                v &= ~(1U << 31);
                if (v == 0U) continue;
            }
            corePb.push1(hBase + sub, v);
        }
    }

    // 4. Raise HEAD_USAGE_BOUNDS on activeHead to allow OLUT in Step 1B, keeping OLUT/OCSC0 disabled for now.
    const uint32_t ahBase = coreHeadBase(activeHead);
    uint32_t headUsage = dispIo.read32(dispIo.ctx, kUdispCoreArmed + ahBase + kCoreHeadUsageBoundsOff);
    if (headUsage == 0xFFFFFFFFU) headUsage = 0U;
    headUsage |= kCoreHeadUsageOlutAllowed;
    corePb.push1(ahBase + kCoreHeadUsageBoundsOff, headUsage);
    corePb.push1(ahBase + kCoreHeadOcsc0ControlOff, 0U);
    corePb.push1(ahBase + kCoreHeadOlutControlOff, 0U);
    corePb.push1(ahBase + kCoreHeadCtxDmaOlutOff, 0U);
    corePb.push1(ahBase + kCoreHeadOffsetOlutOff, 0U);

    // 5. Configure window ownership & format/scaling/ILUT usage bounds for all existing HW windows.
    //    CRITICAL:
    //      - RM_ALLOC(NVC67D) zeroes ASSY where 0 == OWNER_HEAD0, so unused windows MUST be set to OWNER_NONE (0xF).
    //      - Never steal or clobber a window currently owned in ARMED by a different head (Hardware Rule #1).
    const uint32_t effWinMask = ((hwWinMask != 0U && hwWinMask != 0xFFFFFFFFU) ? (hwWinMask & 0xFFU) : 0x3FU) | activeWinMask;
    for (uint32_t w = 0U; w < kMaxHwWindows; ++w) {
        if (((effWinMask >> w) & 1U) == 0U) continue;
        const uint32_t armOwnerRaw = dispIo.read32(dispIo.ctx, kUdispCoreArmed + coreWinSetControl(w));
        const uint32_t armOwner = (armOwnerRaw == 0xFFFFFFFFU) ? kCoreWinOwnerNone : (armOwnerRaw & kCoreWinOwnerMask);
        if (((activeWinMask >> w) & 1U) != 0U) {
            if (armOwner != kCoreWinOwnerNone && armOwner != activeHead) {
                return false;
            }
            const PrecompWinCaps defCap = {true, true, true, true, true, true, false, 4U, 4U, 4096U, 4096U};
            const PrecompWinCaps &wc = hwWinCaps ? hwWinCaps[w] : defCap;
            const bool allow4xH = wc.scalerPresent && (wc.maxHDownscale >= 4U);
            const bool allow4xV = wc.scalerPresent && (wc.maxVDownscale >= 4U);
            const uint32_t maxH = allow4xH ? 4096U : 2048U;
            const uint32_t maxV = allow4xV ? 4096U : 2048U;
            const bool useTaps5 = wc.scalerPresent && (wc.maxPixels5Tap >= viewportWidth) && (allow4xH || allow4xV);
            const uint32_t tapCap = useTaps5 ? wc.maxPixels5Tap : wc.maxPixels2Tap;
            uint32_t maxPixels = computeMaxPixelsFetchedPerLine(viewportWidth, maxH, tapCap);
            const uint32_t armUsage = dispIo.read32(dispIo.ctx, kUdispCoreArmed + coreWinSetUsageBounds(w));
            if (armUsage != 0xFFFFFFFFU && (armUsage & kCoreWinUsageMaxPixelsMask) > maxPixels) {
                maxPixels = armUsage & kCoreWinUsageMaxPixelsMask;
            }
            const uint32_t usageBounds = (maxPixels & kCoreWinUsageMaxPixelsMask) |
                                         kCoreWinUsageIlutAllowed |
                                         (useTaps5 ? kCoreWinUsageTaps5 : kCoreWinUsageTaps2) |
                                         (wc.scalerPresent ? kCoreWinUsageUpscaling : 0U);
            corePb.push1(coreWinSetControl(w), activeHead & kCoreWinOwnerMask);
            corePb.push1(coreWinSetFmtBounds(w), kCoreWinFmtBoundsOverlay);
            corePb.push1(coreWinSetRotFmtBounds(w), 0U);
            corePb.push1(coreWinSetMaxInputScale(w), (maxV << 16) | maxH);
            corePb.push1(coreWinSetUsageBounds(w), usageBounds);
        } else if (armOwner != kCoreWinOwnerNone && armOwner != activeHead) {
            // Preserve active window owned by another head verbatim.
            corePb.push1(coreWinSetControl(w), armOwner);
            corePb.push1(coreWinSetFmtBounds(w), dispIo.read32(dispIo.ctx, kUdispCoreArmed + coreWinSetFmtBounds(w)));
            corePb.push1(coreWinSetRotFmtBounds(w), dispIo.read32(dispIo.ctx, kUdispCoreArmed + coreWinSetRotFmtBounds(w)));
            corePb.push1(coreWinSetMaxInputScale(w), dispIo.read32(dispIo.ctx, kUdispCoreArmed + coreWinSetMaxInputScale(w)));
            corePb.push1(coreWinSetUsageBounds(w), dispIo.read32(dispIo.ctx, kUdispCoreArmed + coreWinSetUsageBounds(w)));
        } else {
            corePb.push1(coreWinSetControl(w), kCoreWinOwnerNone);
            corePb.push1(coreWinSetFmtBounds(w), 0U);
            corePb.push1(coreWinSetRotFmtBounds(w), 0U);
            corePb.push1(coreWinSetMaxInputScale(w), 0U);
            corePb.push1(coreWinSetUsageBounds(w), 0U);
        }
    }

    // 6. Non-interlocked Core UPDATE (windowInterlockMask MUST be 0 when changing window owners!).
    corePb.push1(kCoreMethSetInterlockFlags, 0U);
    corePb.push1(kCoreMethSetWinInterlock, 0U);
    corePb.push1(kCoreMethUpdate, 1U);
    return true;
}

// Phase 4 Step 1B: Atomic Postcomp Identity OLUT Activation (interlocked with win0 BYPASS=DISABLE + ILUT).
// Runs strictly AFTER Step 1A has latched window ownership & usage bounds into Core ARMED/ACTIVE,
// so zero window-owner changes occur here (no Error Code 37 and no Supervisor interrupt!).
// CRITICAL TEGRA234 SILICON NOTE:
//   On Tegra234 Orin (T234D NVDisplay v04_02), NVC673_POSTCOMP_HEAD_HDR_CAPA_OCSC0_PRESENT == 0
//   (the Postcomp OCSC0 3x4 multiplier block is synthesized out), so writing
//   HEAD_SET_OCSC0COEFFICIENT_C00..C23 (0x2244..0x2270) triggers FE_EXCEPT_REASON_RESERVED_METHOD
//   and freezes the shared FE Stage-1/Stage-2 backbone! We match EvoSetOutputLutC5 with
//   disableOcsc0=TRUE (nvkms-evo3.c:5139-5165): keep OCSC0CONTROL=0 (no 0x2244..0x2270 writes)
//   and enable linear interpolation on DIRECT10 Identity OLUT (kLutCtrlDirect10IdentityInterp).
//   Also clears Core completion notifier per HW Bug 1945716 (nvkms-evo3.c:2756).
static inline bool encodeNvc67dCorePostcompOlut(Nvc67ePushbuffer &corePb,
                                                const MmioOps &dispIo,
                                                uint32_t activeHead,
                                                uint32_t hOlutCtx,
                                                uint32_t coreWinInterlockMask,
                                                uint32_t desktopBgArgb = 0xFF000000U) {
    using namespace orin_disp;
    if (!dispIo.read32 || activeHead >= kMaxHeads || hOlutCtx == 0U) {
        return false;
    }
    if (!corePb.ensureSpace(64U)) return false;

    // 1. Disarm Core notifier (WAR HW Bug 1945716).
    corePb.push1(kCoreMethSetCtxDmaNotif, 0U);
    corePb.push1(kCoreMethSetNotifControl, 0U);

    // 2. Program activeHead desktop color, full-range clamp & interpolated DIRECT10 Identity OLUT (OCSC0 disabled).
    const uint32_t ahBase = coreHeadBase(activeHead);
    const uint32_t r16 = ((desktopBgArgb >> 16) & 0xFFU) * 257U;
    const uint32_t g16 = ((desktopBgArgb >> 8) & 0xFFU) * 257U;
    const uint32_t b16 = (desktopBgArgb & 0xFFU) * 257U;
    corePb.push1(ahBase + kCoreHeadDesktopAlphaRed, 0xFFU | (r16 << 16));
    corePb.push1(ahBase + kCoreHeadDesktopGreenBlue, g16 | (b16 << 16));

    const uint32_t clampGreen = dispIo.read32(dispIo.ctx, kUdispCoreArmed + ahBase + kCoreHeadClampGreenOff);
    const uint32_t clampRb    = dispIo.read32(dispIo.ctx, kUdispCoreArmed + ahBase + kCoreHeadClampRedBlueOff);
    if (clampGreen == 0U || clampGreen == 0xFFFFFFFFU) {
        corePb.push1(ahBase + kCoreHeadClampGreenOff, (0xFFFU << 16));
    }
    if (clampRb == 0U || clampRb == 0xFFFFFFFFU) {
        corePb.push1(ahBase + kCoreHeadClampRedBlueOff, (0xFFFU << 16));
    }

    corePb.push1(ahBase + kCoreHeadOcsc0ControlOff, 0U);
    corePb.push1(ahBase + kCoreHeadOlutControlOff, kLutCtrlDirect10IdentityInterp);
    corePb.push1(ahBase + kCoreHeadCtxDmaOlutOff, hOlutCtx);
    corePb.push1(ahBase + kCoreHeadOffsetOlutOff, 0U);
    corePb.push1(ahBase + kCoreHeadOlutFpNormScale, kOlutFpNormScaleDefault);

    // 3. Interlock Core postcomp update with win0 precomp flip on the exact same LOADV edge.
    corePb.push1(kCoreMethSetInterlockFlags, 0U);
    corePb.push1(kCoreMethSetWinInterlock, coreWinInterlockMask);
    corePb.push1(kCoreMethUpdate, 1U);
    return true;
}

// Combined single-buffer helper (for host unit tests or when window ownership is already active).
static inline bool encodeNvc67dCoreActivation(Nvc67ePushbuffer &corePb,
                                              const MmioOps &dispIo,
                                              uint32_t activeHead,
                                              uint32_t viewportWidth,
                                              uint32_t numActiveWins,
                                              uint32_t hwWinMask,
                                              const orin_disp::PrecompWinCaps *winCaps,
                                              uint32_t hOlutCtx,
                                              uint32_t coreWinInterlockMask,
                                              uint32_t desktopBgArgb = 0xFF000000U) {
    using namespace orin_disp;
    if (!dispIo.read32 || activeHead >= kMaxHeads || numActiveWins == 0U ||
        numActiveWins > kOverlayWindows || hOlutCtx == 0U) {
        return false;
    }
    const uint32_t activeWinMask = (1U << numActiveWins) - 1U;
    PrecompWinCaps expandedCaps[kMaxHwWindows] = {};
    for (uint32_t w = 0U; w < kMaxHwWindows; ++w) {
        if (winCaps && w < numActiveWins) {
            expandedCaps[w] = winCaps[w];
        } else {
            expandedCaps[w] = {true, true, true, true, true, true, false, 4U, 4U, 4096U, 4096U};
        }
    }
    Nvc67ePushbuffer tmp = corePb;
    if (!encodeNvc67dCoreWindowSetup(tmp, dispIo, activeHead, viewportWidth,
                                     activeWinMask, hwWinMask, expandedCaps, 0U, 0U)) {
        return false;
    }
    // Strip the trailing non-interlocked 3-method footer (6 dwords = 24 bytes) before appending Postcomp OLUT.
    if (tmp.putBytes < corePb.putBytes + 24U) return false;
    tmp.putBytes -= 24U;
    if (!encodeNvc67dCorePostcompOlut(tmp, dispIo, activeHead, hOlutCtx, coreWinInterlockMask, desktopBgArgb)) {
        return false;
    }
    corePb = tmp;
    return true;
}

struct RpcRgLineIntrEvent {
    uint32_t head;
    uint32_t rgIntr;
};

struct RpcDisplayModesetEvent {
    uint8_t  bModesetStart;
    uint8_t  pad[3];
    uint32_t minRequiredIsoBandwidthKbps;
    uint32_t minRequiredFloorBandwidthKbps;
};
static_assert(sizeof(RpcDisplayModesetEvent) == 12U, "RpcDisplayModesetEvent ABI mismatch");

static inline uint32_t buildDceRmInitRpc(uint8_t *buf, uint32_t cap,
                                         bool bInit, uint32_t disppllKhz,
                                         uint32_t sppllAKhz, uint32_t sppllBKhz) {
    const uint32_t total = static_cast<uint32_t>(sizeof(RpcMessageHeader) + sizeof(RpcDceRmInitPayload));
    if (!buf || cap < total) return 0U;
    __builtin_memset(buf, 0, total);
    auto *hdr = reinterpret_cast<RpcMessageHeader *>(buf);
    hdr->headerVersion    = kRpcHeaderVersionV30;
    hdr->signature        = kRpcSignatureValid;
    hdr->length           = total;
    hdr->function         = kRpcFnDceRmInit;
    hdr->rpcResult        = kRpcResultPending;
    hdr->rpcResultPrivate = kRpcResultPending;
    auto *p = reinterpret_cast<RpcDceRmInitPayload *>(buf + sizeof(RpcMessageHeader));
    p->bInit                      = bInit ? 1U : 0U;
    p->maxDispClkRateDisppll      = disppllKhz;
    p->maxDispClkRateSppllClkouta = sppllAKhz;
    p->maxHubClkRateSppllClkoutb  = sppllBKhz;
    return total;
}

static inline uint32_t buildGspRmAllocRpc(uint8_t *buf, uint32_t cap,
                                          uint32_t hClient, uint32_t hParent,
                                          uint32_t hObject, uint32_t hClass,
                                          const void *params, uint32_t paramsSize) {
    const uint32_t total = static_cast<uint32_t>(sizeof(RpcMessageHeader) + sizeof(RpcGspRmAllocHeader) + paramsSize);
    if (!buf || cap < total) return 0U;
    __builtin_memset(buf, 0, total);
    auto *hdr = reinterpret_cast<RpcMessageHeader *>(buf);
    hdr->headerVersion    = kRpcHeaderVersionV30;
    hdr->signature        = kRpcSignatureValid;
    hdr->length           = total;
    hdr->function         = kRpcFnGspRmAlloc;
    hdr->rpcResult        = kRpcResultPending;
    hdr->rpcResultPrivate = kRpcResultPending;
    auto *a = reinterpret_cast<RpcGspRmAllocHeader *>(buf + sizeof(RpcMessageHeader));
    a->hClient    = hClient;
    a->hParent    = hParent;
    a->hObject    = hObject;
    a->hClass     = hClass;
    a->paramsSize = params ? paramsSize : 0U;
    if (params && paramsSize > 0U) {
        __builtin_memcpy(buf + sizeof(RpcMessageHeader) + sizeof(RpcGspRmAllocHeader), params, paramsSize);
    }
    return total;
}

static inline uint32_t buildGspRmControlRpc(uint8_t *buf, uint32_t cap,
                                            uint32_t hClient, uint32_t hObject,
                                            uint32_t cmd, const void *params, uint32_t paramsSize) {
    const uint32_t total = static_cast<uint32_t>(sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader) + paramsSize);
    if (!buf || cap < total) return 0U;
    __builtin_memset(buf, 0, total);
    auto *hdr = reinterpret_cast<RpcMessageHeader *>(buf);
    hdr->headerVersion    = kRpcHeaderVersionV30;
    hdr->signature        = kRpcSignatureValid;
    hdr->length           = total;
    hdr->function         = kRpcFnGspRmControl;
    hdr->rpcResult        = kRpcResultPending;
    hdr->rpcResultPrivate = kRpcResultPending;
    auto *c = reinterpret_cast<RpcGspRmControlHeader *>(buf + sizeof(RpcMessageHeader));
    c->hClient    = hClient;
    c->hObject    = hObject;
    c->cmd        = cmd;
    c->paramsSize = params ? paramsSize : 0U;
    if (params && paramsSize > 0U) {
        __builtin_memcpy(buf + sizeof(RpcMessageHeader) + sizeof(RpcGspRmControlHeader), params, paramsSize);
    }
    return total;
}

static inline bool parseRgLineIntrEvent(const uint8_t *buf, uint32_t len, RpcRgLineIntrEvent *out) {
    if (!buf || !out || len < sizeof(RpcMessageHeader) + sizeof(RpcRgLineIntrEvent)) return false;
    RpcMessageHeader hdr = {};
    __builtin_memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.signature != kRpcSignatureValid || hdr.function != kRpcEvtRgLineIntr) return false;
    __builtin_memcpy(out, buf + sizeof(RpcMessageHeader), sizeof(*out));
    return true;
}

static inline bool parseDisplayModesetEvent(const uint8_t *buf, uint32_t len, RpcDisplayModesetEvent *out) {
    if (!buf || !out || len < sizeof(RpcMessageHeader) + sizeof(RpcDisplayModesetEvent)) return false;
    RpcMessageHeader hdr = {};
    __builtin_memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.signature != kRpcSignatureValid || hdr.function != kRpcEvtDisplayModeset) return false;
    __builtin_memcpy(out, buf + sizeof(RpcMessageHeader), sizeof(*out));
    return true;
}

// ---------------------------------------------------------------------------
// Hardware Panel Scanline-Locked VBlank PLL (driven by DCE R5 GET_SCANLINE)
// Locks WindowServer to the real physical panel VPLL0 raster clock (0 ppm drift,
// ~2-3 DCE INTID 409 RPCs/frame, zero modeset teardown).
// ---------------------------------------------------------------------------
struct DceScanlineVblankPll {
    uint32_t vactive = 1080U;
    uint32_t vtotal = 1125U;          // CEA-861 1080p60 default; auto-calibrated from HW
    uint32_t nominalPeriodUs = 16667U;
    uint32_t measuredPeriodUs = 16667U;
    uint32_t lastLine = 0U;
    uint64_t lastVblankUs = 0ULL;
    uint64_t vblankCount = 0ULL;
    bool initialized = false;
    bool inVblank = false;

    void reset(uint32_t activeHeight, uint32_t hz) {
        vactive = (activeHeight >= 240U && activeHeight <= 8192U) ? activeHeight : 1080U;
        vtotal = vactive + ((vactive == 1080U) ? 45U : (vactive / 20U));
        const uint32_t safeHz = (hz >= 24U && hz <= 240U) ? hz : 60U;
        nominalPeriodUs = 1000000U / safeHz;
        measuredPeriodUs = nominalPeriodUs;
        lastLine = 0U;
        lastVblankUs = 0ULL;
        vblankCount = 0ULL;
        initialized = false;
        inVblank = false;
    }

    // Feed a real hardware scanline sample from DCE NV0073_CTRL_CMD_SYSTEM_GET_SCANLINE.
    // Returns true ONCE per frame on VBlank entry (line >= vactive) or frame wrap.
    bool observe(uint32_t curLine, uint64_t nowUs) {
        if (curLine == 0xFFFFFFFFU) return false;
        if (curLine >= vtotal && curLine <= vactive + 1024U) {
            vtotal = curLine + 1U;
        }
        if (!initialized) {
            initialized = true;
            lastLine = curLine;
            inVblank = (curLine >= vactive);
            return false;
        }

        const bool nowInVb = (curLine >= vactive);
        const bool enteredVb = (!inVblank && nowInVb);
        // Missed the narrow VBlank window due to scheduling jitter: line wrapped from active back to top.
        const bool missedWrap = (!inVblank && !nowInVb && curLine < lastLine &&
                                 (lastLine - curLine) > (vactive / 4U));

        lastLine = curLine;
        inVblank = nowInVb;

        if (enteredVb || missedWrap) {
            if (lastVblankUs != 0ULL && nowUs > lastVblankUs) {
                const uint64_t delta = nowUs - lastVblankUs;
                if (delta >= (nominalPeriodUs * 3ULL) / 4ULL &&
                    delta <= (nominalPeriodUs * 5ULL) / 4ULL) {
                    measuredPeriodUs = static_cast<uint32_t>((measuredPeriodUs * 7ULL + delta) / 8ULL);
                }
            }
            lastVblankUs = nowUs;
            ++vblankCount;
            return true;
        }
        return false;
    }

    // Recommended wait (in microseconds) before issuing the next GET_SCANLINE RPC.
    uint32_t nextWaitUs(uint32_t curLine, bool justFired) const {
        const uint32_t period = measuredPeriodUs ? measuredPeriodUs : nominalPeriodUs;
        if (justFired) {
            // Sleep ~82% of the frame (leaves ~3 ms headroom before next VBlank).
            return (period * 82U) / 100U;
        }
        if (curLine >= vactive) {
            // Still inside VBlank after already firing: wait for active scanout to start.
            return 1000U;
        }
        const uint32_t linesLeft = vactive - curLine;
        const uint32_t denom = (vtotal > 0U) ? vtotal : (vactive + 45U);
        const uint32_t usLeft = static_cast<uint32_t>((static_cast<uint64_t>(linesLeft) * period) / denom);
        return usLeft;
    }
};

// Direct MMIO NVC67E_GET_LINE (udispWinAssy(0)+0x208) LOADV-phase-locked VBlank PLL.
// Fires once per frame right after hardware LOADV (targetLine = (loadvLine + 3) % vtotal)
// so hwVblankTick() -> latchTick() retires the previous frame BEFORE vsync_notify() wakes
// WindowServer, with zero DCE R5 HSP RPC overhead and sub-30us precision.
struct WinLineVblankPll {
    uint32_t vtotal = 1125U;
    uint32_t targetLine = 44U;
    uint32_t nominalPeriodUs = 16667U;
    uint32_t measuredPeriodUs = 16667U;
    uint32_t lastDist = 0U;
    uint64_t lastVblankUs = 0ULL;
    uint64_t vblankCount = 0ULL;
    bool initialized = false;

    void reset(uint32_t totalLines, uint32_t trigLine, uint32_t hz) {
        vtotal = (totalLines >= 260U && totalLines <= 9000U) ? totalLines : 1125U;
        targetLine = trigLine % vtotal;
        const uint32_t safeHz = (hz >= 24U && hz <= 240U) ? hz : 60U;
        nominalPeriodUs = 1000000U / safeHz;
        measuredPeriodUs = nominalPeriodUs;
        lastDist = 0U;
        lastVblankUs = 0ULL;
        vblankCount = 0ULL;
        initialized = false;
    }

    uint32_t distPastTarget(uint32_t curLine) const {
        const uint32_t line = curLine % vtotal;
        return (line >= targetLine) ? (line - targetLine) : (vtotal - targetLine + line);
    }

    bool observe(uint32_t curLine, uint64_t nowUs) {
        if (curLine == 0xFFFFFFFFU || curLine >= 16384U) return false;
        if (curLine >= vtotal && curLine <= vtotal + 512U) {
            vtotal = curLine + 1U;
            targetLine %= vtotal;
        }
        const uint32_t dist = distPastTarget(curLine);
        if (!initialized) {
            initialized = true;
            lastDist = dist;
            return false;
        }
        const bool crossed = (lastDist > (vtotal / 2U)) && (dist <= (vtotal / 2U));
        lastDist = dist;
        if (crossed) {
            if (lastVblankUs != 0ULL && nowUs > lastVblankUs) {
                const uint64_t delta = nowUs - lastVblankUs;
                if (delta >= (nominalPeriodUs * 3ULL) / 4ULL &&
                    delta <= (nominalPeriodUs * 5ULL) / 4ULL) {
                    measuredPeriodUs = static_cast<uint32_t>((measuredPeriodUs * 7ULL + delta) / 8ULL);
                }
            }
            lastVblankUs = nowUs;
            ++vblankCount;
            return true;
        }
        return false;
    }

    uint32_t nextWaitUs(uint32_t curLine, bool justFired) const {
        const uint32_t period = measuredPeriodUs ? measuredPeriodUs : nominalPeriodUs;
        if (justFired) {
            return (period * 86U) / 100U;
        }
        const uint32_t dist = distPastTarget(curLine);
        const uint32_t linesLeft = (dist == 0U) ? vtotal : (vtotal - dist);
        return static_cast<uint32_t>((static_cast<uint64_t>(linesLeft) * period) / vtotal);
    }
};

} // namespace orin_dce
