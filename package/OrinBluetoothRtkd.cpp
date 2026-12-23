// SPDX-License-Identifier: BSD-2-Clause-Patent
// Userspace USB HCI + Realtek btrtl firmware bridge daemon for Jetson AGX Orin
// M.2 Key-E Realtek RTL8852BE Bluetooth 5.2 (13d3:3570) on macOS 27.3 (26C5035r).
//
// Uses Apple's public IOKit/usb/IOUSBLib.h (IOUSBDeviceInterface182 +
// IOUSBInterfaceInterface190, proven attached to 13d3:3570 in Boot #77b) and
// bridges H4 packets to OrinBluetoothHost (/dev/rtkbt_host <-> /dev/cu.BLTH).
//
// Build on macOS SDK (arm64e-apple-macos27.0):
//   xcrun --sdk macosx clang++ -target arm64e-apple-macos27.0 -std=c++17 -O2 \
//     -Wall -Wextra -Werror -framework IOKit -framework CoreFoundation \
//     OrinBluetoothRtkd.cpp -o OrinBluetoothRtkd

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/usb/IOUSBLib.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "OrinBluetoothIoctl.h"
#include "OrinBluetoothRtk.h"

namespace {

using namespace orin_bt;

static volatile sig_atomic_t gStop = 0;

void onSignal(int) { gStop = 1; }

bool readWholeFile(const char *path, uint8_t **outBuf, size_t *outLen) {
  FILE *f = fopen(path, "rb");
  if (!f) return false;
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return false;
  }
  const long sz = ftell(f);
  if (sz < 0 || sz > 2 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return false;
  }
  uint8_t *buf = static_cast<uint8_t *>(malloc(sz > 0 ? size_t(sz) : 1U));
  if (!buf) {
    fclose(f);
    return false;
  }
  const size_t got = (sz > 0) ? fread(buf, 1, size_t(sz), f) : 0U;
  fclose(f);
  if (got != size_t(sz)) {
    free(buf);
    return false;
  }
  *outBuf = buf;
  *outLen = got;
  return true;
}

bool writeAllFd(int fd, const uint8_t *data, size_t len) {
  size_t off = 0U;
  while (off < len && !gStop) {
    const ssize_t n = write(fd, data + off, len - off);
    if (n > 0) {
      off += size_t(n);
      continue;
    }
    if (n < 0 && errno == EINTR) continue;
    return false;
  }
  return off == len;
}

struct RtkUsbTransport {
  IOUSBDeviceInterface182 **dev = nullptr;
  IOUSBInterfaceInterface190 **intf = nullptr;
  uint16_t vid = 0U;
  uint16_t pid = 0U;
  uint8_t evtPipe = 0U;
  uint8_t aclOutPipe = 0U;
  uint8_t aclInPipe = 0U;
  uint16_t evtMps = 16U;
  uint16_t aclOutMps = 64U;
  uint16_t aclInMps = 64U;
  int hostFd = -1;
  pthread_mutex_t hostWriteLock = PTHREAD_MUTEX_INITIALIZER;
  volatile int fatalErr = 0;

  // Persistent Interrupt IN (EP 0x81) event queue shared between bring-up
  // syncCmd() and steady-state H4 bridge mode. Apple's IOUSBLib forbids
  // ReadPipeTO on Interrupt pipes (Bulk only), so evtRxThread uses blocking
  // ReadPipe() and delivers complete H4 events here with condvar timeouts.
  struct EventQueue {
    static constexpr size_t kCap = 32U;
    static constexpr size_t kMaxBytes = 260U;
    struct Item {
      uint16_t len;
      uint8_t data[kMaxBytes];
    };
    Item items[kCap] = {};
    size_t head = 0U;
    size_t count = 0U;
    bool syncMode = true;
    bool rxRunning = false;
    IOReturn lastReadErr = kIOReturnSuccess;
    uint32_t totalEvents = 0U;
    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
  } evtQ;

  void closeUsb() {
    if (intf) {
      (*intf)->USBInterfaceClose(intf);
      (*intf)->Release(intf);
      intf = nullptr;
    }
    if (dev) {
      (*dev)->USBDeviceClose(dev);
      (*dev)->Release(dev);
      dev = nullptr;
    }
    evtPipe = 0U;
    aclOutPipe = 0U;
    aclInPipe = 0U;
  }

  bool openUsb() {
    CFMutableDictionaryRef match = IOServiceMatching("IOUSBHostDevice");
    if (!match) return false;
    io_iterator_t iter = IO_OBJECT_NULL;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, match, &iter) != KERN_SUCCESS) {
      return false;
    }

    bool found = false;
    io_service_t svc = IO_OBJECT_NULL;
    while (!found && (svc = IOIteratorNext(iter)) != IO_OBJECT_NULL) {
      uint16_t v = 0U, p = 0U;
      CFNumberRef vNum = static_cast<CFNumberRef>(
          IORegistryEntryCreateCFProperty(svc, CFSTR("idVendor"), kCFAllocatorDefault, 0));
      CFNumberRef pNum = static_cast<CFNumberRef>(
          IORegistryEntryCreateCFProperty(svc, CFSTR("idProduct"), kCFAllocatorDefault, 0));
      if (vNum) {
        CFNumberGetValue(vNum, kCFNumberSInt16Type, &v);
        CFRelease(vNum);
      }
      if (pNum) {
        CFNumberGetValue(pNum, kCFNumberSInt16Type, &p);
        CFRelease(pNum);
      }
      if (!isRtl8852beUsbDevice(v, p)) {
        IOObjectRelease(svc);
        continue;
      }

      IOCFPlugInInterface **plug = nullptr;
      SInt32 score = 0;
      const kern_return_t kr = IOCreatePlugInInterfaceForService(
          svc, kIOUSBDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score);
      IOObjectRelease(svc);
      if (kr != KERN_SUCCESS || !plug) continue;

      IOUSBDeviceInterface182 **devIf = nullptr;
      const HRESULT hr = (*plug)->QueryInterface(
          plug, CFUUIDGetUUIDBytes(kIOUSBDeviceInterfaceID182), reinterpret_cast<LPVOID *>(&devIf));
      (*plug)->Release(plug);
      if (hr != S_OK || !devIf) continue;

      IOReturn ir = (*devIf)->USBDeviceOpenSeize(devIf);
      if (ir != kIOReturnSuccess) {
        ir = (*devIf)->USBDeviceOpen(devIf);
      }
      if (ir != kIOReturnSuccess) {
        fprintf(stderr, "OrinBluetoothRtkd: USBDeviceOpen(0x%04x:0x%04x) failed: 0x%x\n",
                v, p, static_cast<unsigned>(ir));
        (*devIf)->Release(devIf);
        continue;
      }

      UInt8 curCfg = 0U;
      if ((*devIf)->GetConfiguration(devIf, &curCfg) != kIOReturnSuccess || curCfg == 0U) {
        IOUSBConfigurationDescriptorPtr cfgDesc = nullptr;
        if ((*devIf)->GetConfigurationDescriptorPtr(devIf, 0U, &cfgDesc) == kIOReturnSuccess &&
            cfgDesc != nullptr) {
          (void)(*devIf)->SetConfiguration(devIf, cfgDesc->bConfigurationValue);
        } else {
          (void)(*devIf)->SetConfiguration(devIf, 1U);
        }
      }

      if (openInterface0(devIf)) {
        dev = devIf;
        vid = v;
        pid = p;
        found = true;
      } else {
        (*devIf)->USBDeviceClose(devIf);
        (*devIf)->Release(devIf);
      }
    }
    IOObjectRelease(iter);
    return found;
  }

  bool openInterface0(IOUSBDeviceInterface182 **devIf) {
    IOUSBFindInterfaceRequest req = {};
    req.bInterfaceClass = kIOUSBFindInterfaceDontCare;
    req.bInterfaceSubClass = kIOUSBFindInterfaceDontCare;
    req.bInterfaceProtocol = kIOUSBFindInterfaceDontCare;
    req.bAlternateSetting = kIOUSBFindInterfaceDontCare;

    io_iterator_t ifIter = IO_OBJECT_NULL;
    if ((*devIf)->CreateInterfaceIterator(devIf, &req, &ifIter) != kIOReturnSuccess) {
      return false;
    }

    bool ok = false;
    io_service_t ifSvc = IO_OBJECT_NULL;
    while (!ok && (ifSvc = IOIteratorNext(ifIter)) != IO_OBJECT_NULL) {
      IOCFPlugInInterface **plug = nullptr;
      SInt32 score = 0;
      const kern_return_t kr = IOCreatePlugInInterfaceForService(
          ifSvc, kIOUSBInterfaceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score);
      IOObjectRelease(ifSvc);
      if (kr != KERN_SUCCESS || !plug) continue;

      IOUSBInterfaceInterface190 **iif = nullptr;
      const HRESULT hr = (*plug)->QueryInterface(
          plug, CFUUIDGetUUIDBytes(kIOUSBInterfaceInterfaceID190),
          reinterpret_cast<LPVOID *>(&iif));
      (*plug)->Release(plug);
      if (hr != S_OK || !iif) continue;

      UInt8 ifNum = 0xffU;
      (void)(*iif)->GetInterfaceNumber(iif, &ifNum);
      if (ifNum != 0U) {
        (*iif)->Release(iif);
        continue;
      }

      IOReturn ir = (*iif)->USBInterfaceOpenSeize(iif);
      if (ir != kIOReturnSuccess) ir = (*iif)->USBInterfaceOpen(iif);
      if (ir != kIOReturnSuccess) {
        fprintf(stderr, "OrinBluetoothRtkd: USBInterfaceOpen(0) failed: 0x%x\n",
                static_cast<unsigned>(ir));
        (*iif)->Release(iif);
        continue;
      }

      UInt8 numEps = 0U;
      (void)(*iif)->GetNumEndpoints(iif, &numEps);
      uint8_t epEvt = 0U, epOut = 0U, epIn = 0U;
      uint16_t mpsEvt = 16U, mpsOut = 64U, mpsIn = 64U;
      for (UInt8 pipe = 1U; pipe <= numEps; ++pipe) {
        UInt8 dir = 0U, num = 0U, xfer = 0U, interval = 0U;
        UInt16 mps = 0U;
        if ((*iif)->GetPipeProperties(iif, pipe, &dir, &num, &xfer, &mps, &interval) !=
            kIOReturnSuccess) {
          continue;
        }
        printf("OrinBluetoothRtkd: if0 pipe=%u ep=0x%02x dir=%u xfer=%u mps=%u intv=%u\n",
               pipe, static_cast<unsigned>((dir == kUSBIn ? 0x80U : 0x00U) | num),
               dir, xfer, mps, interval);
        if (dir == kUSBIn && xfer == kUSBInterrupt && epEvt == 0U) {
          epEvt = pipe;
          mpsEvt = mps ? mps : 16U;
        } else if (dir == kUSBOut && xfer == kUSBBulk && epOut == 0U) {
          epOut = pipe;
          mpsOut = mps ? mps : 64U;
        } else if (dir == kUSBIn && xfer == kUSBBulk && epIn == 0U) {
          epIn = pipe;
          mpsIn = mps ? mps : 64U;
        }
      }
      if (epEvt && epOut && epIn) {
        intf = iif;
        evtPipe = epEvt;
        aclOutPipe = epOut;
        aclInPipe = epIn;
        evtMps = mpsEvt;
        aclOutMps = mpsOut;
        aclInMps = mpsIn;
        ok = true;
      } else {
        fprintf(stderr, "OrinBluetoothRtkd: interface 0 missing pipes (evt=%u out=%u in=%u)\n",
                epEvt, epOut, epIn);
        (*iif)->USBInterfaceClose(iif);
        (*iif)->Release(iif);
      }
    }
    IOObjectRelease(ifIter);
    return ok;
  }

  Status sendHciCmdRaw(const uint8_t *cmdBytes, size_t cmdLen, uint32_t timeoutMs = 2000U) {
    if (!dev || !cmdBytes || cmdLen < 3U || cmdLen > kHciMaxCmdBytes) return Status::BadArgument;
    IOUSBDevRequestTO req = {};
    req.bmRequestType = kUsbReqTypeHciCmd;
    req.bRequest = kUsbReqHciCmd;
    req.wValue = 0U;
    req.wIndex = 0U;
    req.wLength = static_cast<UInt16>(cmdLen);
    req.pData = const_cast<uint8_t *>(cmdBytes);
    req.noDataTimeout = timeoutMs;
    req.completionTimeout = timeoutMs;
    const IOReturn ir = (*dev)->DeviceRequestTO(dev, &req);
    if (ir != kIOReturnSuccess) {
      fprintf(stderr,
              "OrinBluetoothRtkd: EP0 DeviceRequestTO(rt=0x%02x req=0x%02x op=0x%04x len=%zu) "
              "failed: 0x%08x\n",
              req.bmRequestType, req.bRequest, readLe16(cmdBytes), cmdLen,
              static_cast<unsigned>(ir));
      return (ir == kIOUSBTransactionTimeout) ? Status::Timeout : Status::IoError;
    }
    return Status::Ok;
  }

  Status sendAclRaw(const uint8_t *aclBytes, size_t aclLen, uint32_t timeoutMs = 2000U) {
    if (!intf || !aclBytes || aclLen < 4U || aclLen > kHciMaxAclBytes) return Status::BadArgument;
    const IOReturn ir = (*intf)->WritePipeTO(
        intf, aclOutPipe, const_cast<uint8_t *>(aclBytes), static_cast<UInt32>(aclLen),
        timeoutMs, timeoutMs);
    if (ir != kIOReturnSuccess) {
      fprintf(stderr, "OrinBluetoothRtkd: EP2 WritePipeTO(pipe=%u len=%zu) failed: 0x%08x\n",
              aclOutPipe, aclLen, static_cast<unsigned>(ir));
      return (ir == kIOUSBTransactionTimeout) ? Status::Timeout : Status::IoError;
    }
    return Status::Ok;
  }

  // Synchronous HCI command helper used during btrtl firmware bring-up.
  // Relies on persistent evtRxThread (blocking ReadPipe on Interrupt EP 0x81).
  Status syncCmd(uint16_t opcode, const uint8_t *params, uint8_t plen,
                 uint8_t *rspOut, size_t rspCap, size_t *rspLen, uint32_t timeoutMs = 2000U) {
    uint8_t raw[kHciMaxCmdBytes] = {};
    writeLe16(raw, opcode);
    raw[2] = plen;
    if (plen > 0U && params) memcpy(raw + 3U, params, plen);

    pthread_mutex_lock(&evtQ.mu);
    if (evtQ.lastReadErr != kIOReturnSuccess || !evtQ.rxRunning) {
      const IOReturn err = evtQ.lastReadErr;
      const bool running = evtQ.rxRunning;
      pthread_mutex_unlock(&evtQ.mu);
      fprintf(stderr,
              "OrinBluetoothRtkd: syncCmd 0x%04x pre-check failed (rxRunning=%u err=0x%08x)\n",
              opcode, running ? 1U : 0U, static_cast<unsigned>(err));
      return Status::IoError;
    }
    // Discard any stale events queued before this command.
    evtQ.head = 0U;
    evtQ.count = 0U;
    pthread_mutex_unlock(&evtQ.mu);

    const Status st = sendHciCmdRaw(raw, size_t(plen) + 3U, timeoutMs);
    if (st != Status::Ok) return st;

    struct timespec deadline = {};
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += static_cast<time_t>(timeoutMs / 1000U);
    deadline.tv_nsec += static_cast<long>((timeoutMs % 1000U) * 1000000UL);
    if (deadline.tv_nsec >= 1000000000L) {
      deadline.tv_sec += 1;
      deadline.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&evtQ.mu);
    for (;;) {
      while (evtQ.count > 0U) {
        const EventQueue::Item &it = evtQ.items[evtQ.head];
        const size_t h4Len = it.len;
        uint8_t local[EventQueue::kMaxBytes];
        memcpy(local, it.data, h4Len);
        evtQ.head = (evtQ.head + 1U) % EventQueue::kCap;
        evtQ.count--;

        // h4: [0x04, evt_code, plen, num_cmd, op_lo, op_hi, params...]
        if (h4Len >= 6U && local[1] == kHciEvtCommandComplete && readLe16(local + 4U) == opcode) {
          const size_t body = h4Len - 6U;
          const size_t copy = (body < rspCap) ? body : rspCap;
          if (copy > 0U && rspOut) memcpy(rspOut, local + 6U, copy);
          if (rspLen) *rspLen = body;
          pthread_mutex_unlock(&evtQ.mu);
          return Status::Ok;
        }
        // Check Command Status (0x0f) for immediate error reporting on our opcode.
        if (h4Len >= 7U && local[1] == kHciEvtCommandStatus &&
            readLe16(local + 5U) == opcode && local[3] != 0U) {
          const uint8_t hciStatus = local[3];
          pthread_mutex_unlock(&evtQ.mu);
          fprintf(stderr, "OrinBluetoothRtkd: syncCmd 0x%04x CommandStatus err=0x%02x\n",
                  opcode, hciStatus);
          return Status::DeviceError;
        }
      }

      if (evtQ.lastReadErr != kIOReturnSuccess || !evtQ.rxRunning) {
        const IOReturn err = evtQ.lastReadErr;
        const bool running = evtQ.rxRunning;
        pthread_mutex_unlock(&evtQ.mu);
        fprintf(stderr,
                "OrinBluetoothRtkd: syncCmd 0x%04x aborted (rxRunning=%u err=0x%08x)\n",
                opcode, running ? 1U : 0U, static_cast<unsigned>(err));
        return Status::IoError;
      }

      const int rc = pthread_cond_timedwait(&evtQ.cv, &evtQ.mu, &deadline);
      if (rc == ETIMEDOUT) {
        const uint32_t seen = evtQ.totalEvents;
        pthread_mutex_unlock(&evtQ.mu);
        fprintf(stderr, "OrinBluetoothRtkd: syncCmd 0x%04x timeout (%u ms, totalEvents=%u)\n",
                opcode, timeoutMs, seen);
        return Status::Timeout;
      }
    }
  }

  HciSyncOps hciSyncOps() {
    HciSyncOps o = {};
    o.ctx = this;
    o.cmdSync = [](void *ctx, uint16_t op, const uint8_t *p, uint8_t plen,
                   uint8_t *r, size_t rcap, size_t *rlen) -> Status {
      return static_cast<RtkUsbTransport *>(ctx)->syncCmd(op, p, plen, r, rcap, rlen);
    };
    o.cmdNoWait = [](void *ctx, uint16_t op, const uint8_t *p, uint8_t plen) -> Status {
      uint8_t raw[kHciMaxCmdBytes] = {};
      writeLe16(raw, op);
      raw[2] = plen;
      if (plen > 0U && p) memcpy(raw + 3U, p, plen);
      return static_cast<RtkUsbTransport *>(ctx)->sendHciCmdRaw(raw, size_t(plen) + 3U, 1000U);
    };
    o.sleepMs = [](void *, uint32_t ms) { usleep(ms * 1000U); };
    return o;
  }

  bool pushH4ToHost(const uint8_t *h4, size_t len) {
    pthread_mutex_lock(&hostWriteLock);
    const bool ok = writeAllFd(hostFd, h4, len);
    pthread_mutex_unlock(&hostWriteLock);
    return ok;
  }
};

void *evtRxThread(void *arg) {
  auto *tr = static_cast<RtkUsbTransport *>(arg);
  UsbEventAssembler asmEvt;
  uint8_t buf[64] = {};
  unsigned stallRetries = 0U;

  while (!gStop && !tr->fatalErr) {
    UInt32 len = (tr->evtMps <= sizeof(buf)) ? tr->evtMps : sizeof(buf);
    const IOReturn ir = (*tr->intf)->ReadPipe(tr->intf, tr->evtPipe, buf, &len);
    if (ir != kIOReturnSuccess) {
      if (ir == kIOReturnAborted || gStop) break;
      if (ir == kIOUSBPipeStalled && stallRetries < 3U) {
        stallRetries++;
        fprintf(stderr, "OrinBluetoothRtkd: EVT pipe=%u stalled (retry %u), clearing stall\n",
                tr->evtPipe, stallRetries);
        (void)(*tr->intf)->ClearPipeStallBothEnds(tr->intf, tr->evtPipe);
        continue;
      }
      fprintf(stderr, "OrinBluetoothRtkd: EVT ReadPipe(pipe=%u mps=%u) err 0x%08x\n",
              tr->evtPipe, tr->evtMps, static_cast<unsigned>(ir));
      pthread_mutex_lock(&tr->evtQ.mu);
      tr->evtQ.lastReadErr = ir;
      pthread_cond_broadcast(&tr->evtQ.cv);
      pthread_mutex_unlock(&tr->evtQ.mu);
      tr->fatalErr = 1;
      break;
    }
    stallRetries = 0U;
    if (len == 0U) continue;
    asmEvt.feed(buf, len, [&](const uint8_t *h4, size_t h4Len) {
      pthread_mutex_lock(&tr->evtQ.mu);
      tr->evtQ.totalEvents++;
      if (tr->evtQ.syncMode) {
        if (h4Len <= RtkUsbTransport::EventQueue::kMaxBytes) {
          if (tr->evtQ.count == RtkUsbTransport::EventQueue::kCap) {
            tr->evtQ.head = (tr->evtQ.head + 1U) % RtkUsbTransport::EventQueue::kCap;
            tr->evtQ.count--;
          }
          const size_t tail = (tr->evtQ.head + tr->evtQ.count) % RtkUsbTransport::EventQueue::kCap;
          tr->evtQ.items[tail].len = static_cast<uint16_t>(h4Len);
          memcpy(tr->evtQ.items[tail].data, h4, h4Len);
          tr->evtQ.count++;
          pthread_cond_broadcast(&tr->evtQ.cv);
        }
        pthread_mutex_unlock(&tr->evtQ.mu);
      } else {
        pthread_mutex_unlock(&tr->evtQ.mu);
        if (!tr->pushH4ToHost(h4, h4Len)) tr->fatalErr = 1;
      }
    });
  }

  pthread_mutex_lock(&tr->evtQ.mu);
  tr->evtQ.rxRunning = false;
  pthread_cond_broadcast(&tr->evtQ.cv);
  pthread_mutex_unlock(&tr->evtQ.mu);
  return nullptr;
}

void *aclRxThread(void *arg) {
  auto *tr = static_cast<RtkUsbTransport *>(arg);
  UsbAclAssembler asmAcl;
  uint8_t buf[1024] = {};
  while (!gStop && !tr->fatalErr) {
    UInt32 len = sizeof(buf);
    const IOReturn ir = (*tr->intf)->ReadPipe(tr->intf, tr->aclInPipe, buf, &len);
    if (ir != kIOReturnSuccess) {
      if (ir == kIOReturnAborted) break;
      fprintf(stderr, "OrinBluetoothRtkd: ACL ReadPipe err 0x%x\n", static_cast<unsigned>(ir));
      tr->fatalErr = 1;
      break;
    }
    if (len == 0U) continue;
    asmAcl.feed(buf, len, [&](const uint8_t *h4, size_t h4Len) {
      if (!tr->pushH4ToHost(h4, h4Len)) tr->fatalErr = 1;
    });
  }
  return nullptr;
}

void *h4TxThread(void *arg) {
  auto *tr = static_cast<RtkUsbTransport *>(arg);
  H4TxParser parser;
  uint8_t buf[1024] = {};
  while (!gStop && !tr->fatalErr) {
    struct pollfd pfd = {};
    pfd.fd = tr->hostFd;
    pfd.events = POLLIN;
    const int prc = poll(&pfd, 1, 200);
    if (prc == 0) continue;
    if (prc < 0) {
      if (errno == EINTR) continue;
      fprintf(stderr, "OrinBluetoothRtkd: hostFd poll err=%d\n", errno);
      tr->fatalErr = 1;
      break;
    }
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
    const ssize_t n = read(tr->hostFd, buf, sizeof(buf));
    if (n < 0) {
      if (errno == EINTR || errno == EAGAIN) continue;
      fprintf(stderr, "OrinBluetoothRtkd: hostFd read err=%d\n", errno);
      tr->fatalErr = 1;
      break;
    }
    if (n == 0) break;
    parser.feed(buf, size_t(n), [&](H4Type type, const uint8_t *payload, size_t len) {
      Status st = Status::Ok;
      if (type == kH4Cmd) {
        st = tr->sendHciCmdRaw(payload, len, 2000U);
      } else if (type == kH4Acl) {
        st = tr->sendAclRaw(payload, len, 2000U);
      }
      if (st != Status::Ok) {
        tr->fatalErr = 1;
      }
    });
  }
  return nullptr;
}

bool loadFirmwarePair(const char *fwDir, uint8_t **fwBuf, size_t *fwLen,
                      uint8_t **cfgBuf, size_t *cfgLen, const char **pickedName) {
  char fwPath[512] = {};
  char cfgPath[512] = {};

  // Primary: Jetson BSP hardware-verified rtl8852bu_fw (0xdac834ce) + 14B board config.
  snprintf(fwPath, sizeof(fwPath), "%s/rtl8852bu_fw", fwDir);
  snprintf(cfgPath, sizeof(cfgPath), "%s/rtl8852bu_config", fwDir);
  if (readWholeFile(fwPath, fwBuf, fwLen)) {
    if (!readWholeFile(cfgPath, cfgBuf, cfgLen)) {
      *cfgBuf = nullptr;
      *cfgLen = 0U;
    }
    *pickedName = "rtl8852bu_fw";
    return true;
  }

  // Fallback: mainline linux-firmware rtl8852bu_fw.bin (0xdbc6b20f) + rtl8852bu_config.bin.
  snprintf(fwPath, sizeof(fwPath), "%s/rtl8852bu_fw.bin", fwDir);
  snprintf(cfgPath, sizeof(cfgPath), "%s/rtl8852bu_config.bin", fwDir);
  if (readWholeFile(fwPath, fwBuf, fwLen)) {
    if (!readWholeFile(cfgPath, cfgBuf, cfgLen)) {
      *cfgBuf = nullptr;
      *cfgLen = 0U;
    }
    *pickedName = "rtl8852bu_fw.bin";
    return true;
  }
  return false;
}

} // namespace

int main(int argc, char **argv) {
  bool probeOnly = false;
  const char *fwDir = "/private/var/ngpu/firmware/rtl_bt";
  const char *devPath = ORIN_BT_HOST_DEV_PATH;

  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--probe-only") == 0) {
      probeOnly = true;
    } else if (strcmp(argv[i], "--fw-dir") == 0 && i + 1 < argc) {
      fwDir = argv[++i];
    } else if (strcmp(argv[i], "--dev") == 0 && i + 1 < argc) {
      devPath = argv[++i];
    } else {
      fprintf(stderr, "Usage: %s [--probe-only] [--fw-dir PATH] [--dev PATH]\n", argv[0]);
      return 2;
    }
  }

  signal(SIGINT, onSignal);
  signal(SIGTERM, onSignal);
  setvbuf(stdout, nullptr, _IOLBF, 0);
  setvbuf(stderr, nullptr, _IOLBF, 0);

  uint8_t *fw = nullptr, *cfg = nullptr;
  size_t fwLen = 0U, cfgLen = 0U;
  const char *picked = nullptr;
  if (!loadFirmwarePair(fwDir, &fw, &fwLen, &cfg, &cfgLen, &picked)) {
    fprintf(stderr, "OrinBluetoothRtkd: missing rtl8852bu_fw(.bin) in %s\n", fwDir);
    return 1;
  }
  printf("OrinBluetoothRtkd: loaded %s (%zu B) + config (%zu B)\n", picked, fwLen, cfgLen);

  RtkUsbTransport tr;
  for (unsigned attempt = 0U; attempt < 60U && !gStop; ++attempt) {
    if (tr.openUsb()) break;
    if (probeOnly && attempt >= 5U) break;
    usleep(500 * 1000U);
  }
  if (!tr.dev || !tr.intf) {
    fprintf(stderr, "OrinBluetoothRtkd: RTL8852BE USB device (13d3:3570) not found\n");
    free(fw);
    free(cfg);
    return 1;
  }
  printf("OrinBluetoothRtkd: opened USB 0x%04x:0x%04x (pipes evt=%u/%u out=%u/%u in=%u/%u)\n",
         tr.vid, tr.pid, tr.evtPipe, tr.evtMps, tr.aclOutPipe, tr.aclOutMps,
         tr.aclInPipe, tr.aclInMps);

  // Arm persistent Interrupt IN (EP 0x81) reader BEFORE sending the first HCI
  // command (matching Linux btusb.c and avoiding ReadPipeTO on Interrupt pipes).
  pthread_t tEvt;
  tr.evtQ.syncMode = true;
  tr.evtQ.rxRunning = true;
  tr.evtQ.lastReadErr = kIOReturnSuccess;
  if (pthread_create(&tEvt, nullptr, evtRxThread, &tr) != 0) {
    fprintf(stderr, "OrinBluetoothRtkd: pthread_create(evtRxThread) failed\n");
    free(fw);
    free(cfg);
    tr.closeUsb();
    return 1;
  }
  usleep(20 * 1000U);

  static uint8_t scratch[131072];
  RtlBringUpReport rep = {};
  const Status st = runRtl8852beBringUp(tr.hciSyncOps(), fw, fwLen, cfg, cfgLen,
                                        scratch, sizeof(scratch), &rep);
  free(fw);
  free(cfg);
  if (st != Status::Ok) {
    fprintf(stderr, "OrinBluetoothRtkd: btrtl bring-up failed (status=%u init=%04x:%04x rom=%u)\n",
            static_cast<unsigned>(st), rep.initialVer.hciRev, rep.initialVer.lmpSubver,
            rep.romVersion);
    tr.fatalErr = 1;
    (*tr.intf)->AbortPipe(tr.intf, tr.evtPipe);
    pthread_join(tEvt, nullptr);
    tr.closeUsb();
    return 1;
  }

  // Send standard HCI_Reset so bluetoothd inherits a clean controller state.
  uint8_t resetRsp[4] = {};
  size_t resetLen = 0U;
  const Status rstSt = tr.syncCmd(kHciOpReset, nullptr, 0U, resetRsp, sizeof(resetRsp), &resetLen);
  printf("OrinBluetoothRtkd: bring-up OK rom=%u key=%u frags=%u bytes=%zu ver=%04x:%04x reset=%u",
         rep.romVersion, rep.keyId, rep.fragmentsSent, rep.imageBytes,
         rep.finalVer.hciRev, rep.finalVer.lmpSubver, static_cast<unsigned>(rstSt));
  if (rep.haveBdAddr) {
    printf(" bdaddr=%02X:%02X:%02X:%02X:%02X:%02X",
           rep.bdAddr[5], rep.bdAddr[4], rep.bdAddr[3],
           rep.bdAddr[2], rep.bdAddr[1], rep.bdAddr[0]);
  }
  printf("\n");

  if (probeOnly) {
    tr.fatalErr = 1;
    (*tr.intf)->AbortPipe(tr.intf, tr.evtPipe);
    pthread_join(tEvt, nullptr);
    tr.closeUsb();
    return 0;
  }

  for (unsigned attempt = 0U; attempt < 60U && !gStop; ++attempt) {
    tr.hostFd = open(devPath, O_RDWR);
    if (tr.hostFd >= 0) break;
    usleep(250 * 1000U);
  }
  if (tr.hostFd < 0) {
    fprintf(stderr, "OrinBluetoothRtkd: failed to open %s (errno=%d)\n", devPath, errno);
    tr.fatalErr = 1;
    (*tr.intf)->AbortPipe(tr.intf, tr.evtPipe);
    pthread_join(tEvt, nullptr);
    tr.closeUsb();
    return 1;
  }

  struct orin_bt_ready_info ready = {};
  ready.enabled = 1U;
  ready.error = 0;
  ready.speed = ORIN_BT_NOMINAL_SPEED;
  ready.fw_version = (uint32_t(rep.finalVer.hciRev) << 16) | uint32_t(rep.finalVer.lmpSubver);
  ready.have_bd_addr = rep.haveBdAddr ? 1U : 0U;
  if (rep.haveBdAddr) memcpy(ready.bd_addr, rep.bdAddr, 6U);
  snprintf(ready.firmware, sizeof(ready.firmware), "rtl8852bu-%04x%04x",
           rep.finalVer.hciRev, rep.finalVer.lmpSubver);

  // Switch evtRxThread from bring-up sync queue to direct /dev/rtkbt_host
  // forwarding BEFORE signaling READY so no post-ready event can be dropped.
  pthread_mutex_lock(&tr.evtQ.mu);
  tr.evtQ.head = 0U;
  tr.evtQ.count = 0U;
  tr.evtQ.syncMode = false;
  pthread_mutex_unlock(&tr.evtQ.mu);

  if (ioctl(tr.hostFd, ORIN_BT_IOC_SET_READY, &ready) != 0) {
    fprintf(stderr, "OrinBluetoothRtkd: ORIN_BT_IOC_SET_READY failed (errno=%d)\n", errno);
    tr.fatalErr = 1;
    (*tr.intf)->AbortPipe(tr.intf, tr.evtPipe);
    pthread_join(tEvt, nullptr);
    close(tr.hostFd);
    tr.closeUsb();
    return 1;
  }
  printf("OrinBluetoothRtkd: /dev/cu.BLTH bridge active (fw=%s)\n", ready.firmware);

  pthread_t tAcl, tTx;
  pthread_create(&tAcl, nullptr, aclRxThread, &tr);
  pthread_create(&tTx, nullptr, h4TxThread, &tr);

  while (!gStop && !tr.fatalErr) {
    usleep(100 * 1000U);
  }

  (*tr.intf)->AbortPipe(tr.intf, tr.evtPipe);
  (*tr.intf)->AbortPipe(tr.intf, tr.aclInPipe);
  close(tr.hostFd);
  tr.hostFd = -1;

  pthread_join(tEvt, nullptr);
  pthread_join(tAcl, nullptr);
  pthread_join(tTx, nullptr);
  tr.closeUsb();
  printf("OrinBluetoothRtkd: exiting (stop=%d fatal=%d)\n", int(gStop), tr.fatalErr);
  return tr.fatalErr ? 1 : 0;
}
