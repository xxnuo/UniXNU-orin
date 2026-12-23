// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS 27.3 (26C5035r) standalone Wi-Fi IOEthernetController (en1) +
// IOEthernetInterface (IFNET_SUBFAMILY_WIFI, IOClassNameOverride="IO80211Controller")
// + type-0 Apple80211 IOUserClient for Jetson AGX Orin RTL8852BE.
//
// Coexists cleanly alongside OrinEthernet (en0 RTL8125B 2.5GbE) without
// modifying OrinEthernet.cpp. Validated against net-ether-26C5035r.json
// (400 controller slots + 346 interface slots).
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/OSKextLib.h>
#include <kern/thread.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <net/kpi_interface.h>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#define __PRIVATE_SPI__
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#include <IOKit/network/IOOutputQueue.h>
#pragma clang diagnostic pop

static_assert(sizeof(IOEthernetController) == ORIN_WIFI_CONTROLLER_SIZE,
              "IOEthernetController size matches 26C5035r collection");
static_assert(sizeof(IOEthernetInterface) == ORIN_WIFI_INTERFACE_SIZE,
              "IOEthernetInterface size matches 26C5035r collection");

extern kmod_info_t g_kernel_kmod_info;
extern "C" void orin_wifi_ctrl_static_init(void) __asm__("__GLOBAL__sub_I_OrinWifiController.cpp");
extern "C" volatile int orin_wifi_ctrl_state = 0;

#define ORIN_SIOCSA80211 0x802869c8UL
#define ORIN_SIOCGA80211 0xc02869c9UL

namespace {

int (*volatile gWifiOutput)(mbuf_t) = nullptr;
int (*volatile gWifiRequest)(unsigned long, void *) = nullptr;
int (*volatile gWifiKernelRequest)(unsigned long, void *, void *, uint32_t) = nullptr;
volatile bool gWifiLink = false;
uint8_t gInitialMac[6] = {0x02u, 0x54u, 0x32u, 0x88u, 0x52u, 0x01u};

} // namespace

// Type-0 Apple80211 IOUserClient matching CoreWiFi / airportd on macOS 27.3 (26C5035r).
class OrinWifiUserClient : public IOUserClient {
  OSDeclareDefaultStructors(OrinWifiUserClient)
  enum { kInputSize = 0x3c30, kRequestAt = 0x3c08, kDataAt = 8, kDataMax = 0x3c00 };
  bool administrator = false;

public:
  bool initWithTask(task_t owningTask, void *securityID, UInt32 type) override {
    if (!IOUserClient::initWithTask(owningTask, securityID, type)) return false;
    administrator = clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
    return true;
  }

  IOReturn clientClose() override {
    terminate();
    return kIOReturnSuccess;
  }

  static IOReturn answerByte(IOExternalMethodArguments *args, uint8_t value) {
    if (!args || !args->structureOutput || args->structureOutputSize < 1) return kIOReturnBadArgument;
    *static_cast<uint8_t *>(args->structureOutput) = value;
    args->structureOutputSize = 1;
    return kIOReturnSuccess;
  }

  IOReturn request(IOExternalMethodArguments *args) {
    int (*handler)(unsigned long, void *, void *, uint32_t) = gWifiKernelRequest;
    if (!handler || !args) return ENXIO;
    uint8_t *input = static_cast<uint8_t *>(IOMallocData(kInputSize));
    if (!input) return kIOReturnNoMemory;
    IOReturn result = kIOReturnBadArgument;
    bool have = false;
    if (IOMemoryDescriptor *in = args->structureInputDescriptor) {
      if (in->getLength() == kInputSize && in->prepare() == kIOReturnSuccess) {
        have = (in->readBytes(0, input, kInputSize) == kInputSize);
        in->complete();
      }
    } else if (args->structureInput && args->structureInputSize == kInputSize) {
      memcpy(input, args->structureInput, kInputSize);
      have = true;
    }
    if (have) {
      uint32_t code = 0, sent = 0, length = 0;
      memcpy(&code, input, 4);
      memcpy(&sent, input + 4, 4);
      memcpy(&length, input + kRequestAt + 24, 4);
      const bool set = (code == ORIN_SIOCSA80211);
      const uint32_t room = args->structureOutputDescriptor
                                ? static_cast<uint32_t>(args->structureOutputDescriptorSize)
                                : args->structureOutputSize;
      if (!length) {
        if (set) length = sent;
        else if (sent) length = (sent < room) ? sent : room;
        else if (room > 4) length = (room < kDataMax) ? room : static_cast<uint32_t>(kDataMax);
        memcpy(input + kRequestAt + 24, &length, 4);
      }
      if ((set || code == ORIN_SIOCGA80211) && length <= kDataMax && sent <= kDataMax) {
        if (set && !administrator) {
          result = kIOReturnNotPrivileged;
        } else {
          if (sent < length) memset(input + kDataAt + sent, 0, length - sent);
          result = static_cast<IOReturn>(handler(code, input + kRequestAt, input + kDataAt, length));
          if (!result && !set) {
            uint32_t value = 0;
            memcpy(&value, input + kRequestAt + 20, 4);
            memcpy(&length, input + kRequestAt + 24, 4);
            if (length > kDataMax) length = kDataMax;
            const void *from = length ? static_cast<const void *>(input + kDataAt) : &value;
            const uint32_t bytes = length ? length : 4;
            if (IOMemoryDescriptor *out = args->structureOutputDescriptor) {
              const uint32_t n = (bytes < args->structureOutputDescriptorSize)
                                     ? bytes
                                     : static_cast<uint32_t>(args->structureOutputDescriptorSize);
              if (out->prepare() != kIOReturnSuccess) {
                result = kIOReturnVMError;
              } else {
                if (out->writeBytes(0, from, n) != n) result = kIOReturnVMError;
                else args->structureOutputDescriptorSize = n;
                out->complete();
              }
            } else if (args->structureOutput) {
              const uint32_t n = (bytes < args->structureOutputSize) ? bytes : args->structureOutputSize;
              memcpy(args->structureOutput, from, n);
              args->structureOutputSize = n;
            }
          }
        }
      }
    }
    IOFreeData(input, kInputSize);
    return result;
  }

  IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
                          IOExternalMethodDispatch *, OSObject *, void *) override {
    switch (selector) {
      case 0: return request(args);
      case 1: return answerByte(args, 1); // requests go through this user client
      case 5: return answerByte(args, 0); // events via KEV socket
      case 7: return answerByte(args, 0); // not DriverKit
      default: return kIOReturnUnsupported;
    }
  }
};

OSDefineMetaClassAndStructors(OrinWifiUserClient, IOUserClient)

class OrinWifiInterface : public IOEthernetInterface {
  OSDeclareDefaultStructors(OrinWifiInterface)

public:
  const char *getNamePrefix() const override { return "en"; }

  SInt32 performCommand(IONetworkController *controller, unsigned long cmd,
                        void *arg0, void *arg1) override {
    if (cmd == ORIN_SIOCSA80211 || cmd == ORIN_SIOCGA80211) {
      int (*req)(unsigned long, void *) = gWifiRequest;
      if (!req || !arg1) return ENXIO;
      return req(cmd, arg1);
    }
    return IOEthernetInterface::performCommand(controller, cmd, arg0, arg1);
  }

  IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                         IOUserClient **handler) override {
    if (type != 0) return IOEthernetInterface::newUserClient(owningTask, securityID, type, handler);
    if (!gWifiKernelRequest) return kIOReturnNotReady;
    OrinWifiUserClient *client = OSTypeAlloc(OrinWifiUserClient);
    if (!client || !client->initWithTask(owningTask, securityID, type)) {
      OSSafeReleaseNULL(client);
      return kIOReturnNoMemory;
    }
    if (!client->attach(this)) {
      client->release();
      return kIOReturnError;
    }
    if (!client->start(this)) {
      client->detach(this);
      client->release();
      return kIOReturnError;
    }
    *handler = client;
    return kIOReturnSuccess;
  }

  IOReturn attachToDataLinkLayer(IOOptionBits options, void *parameter) override {
    setInterfaceSubType(IFNET_SUBFAMILY_WIFI);
    const IOReturn rc = IOEthernetInterface::attachToDataLinkLayer(options, parameter);
    if (rc == kIOReturnSuccess) {
      char name[16];
      snprintf(name, sizeof(name), "%s%u", getNamePrefix(), getUnitNumber());
      setProperty("IOInterfaceName", name);
      IOLog("OrinWifiController: attached Wi-Fi interface %s\n", name);
    }
    return rc;
  }
};

OSDefineMetaClassAndStructors(OrinWifiInterface, IOEthernetInterface)

class OrinWifiController : public IOEthernetController {
  OSDeclareDefaultStructors(OrinWifiController)
  IOEthernetInterface *interface = nullptr;
  const IONetworkMedium *medium = nullptr;
  uint8_t address[6] = {};
  uint64_t linkSpeedBps = 1200ULL * 1000ULL * 1000ULL;

public:
  bool enabled = false;

  bool start(IOService *provider) override {
    if (!IOEthernetController::start(provider)) return false;
    memcpy(address, gInitialMac, sizeof(address));
    OSDictionary *media = OSDictionary::withCapacity(1);
    IONetworkMedium *med = IONetworkMedium::medium(
        IOMediumType(kIOMediumIEEE80211Auto), linkSpeedBps);
    const bool ok = media && med && IONetworkMedium::addMedium(media, med) &&
                    publishMediumDictionary(media);
    medium = ok ? IONetworkMedium::getMediumWithType(getMediumDictionary(), med->getType()) : nullptr;
    OSSafeReleaseNULL(med);
    OSSafeReleaseNULL(media);
    if (!ok || !medium || !setSelectedMedium(medium)) return false;
    setProperty("IOBuiltin", true);
    setProperty("IOClassNameOverride", "IO80211Controller");
    if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&interface), false)) return false;
    interface->setProperty("IOBuiltin", true);
    interface->setProperty("IO80211InterfaceRole", "Infrastructure");
    interface->setProperty("NativeSandboxGrantProcess",
                           "airportd,sharingd,wifivelocityd,wifip2pd,rapportd");
    interface->registerService();
    return true;
  }

  void stop(IOService *provider) override {
    if (interface) {
      detachInterface(interface);
      OSSafeReleaseNULL(interface);
    }
    IOEthernetController::stop(provider);
  }

  UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }

  IONetworkInterface *createInterface() override {
    OrinWifiInterface *made = OSTypeAlloc(OrinWifiInterface);
    if (made && !made->init(this)) OSSafeReleaseNULL(made);
    return made;
  }

  IOReturn getHardwareAddress(IOEthernetAddress *out) override {
    if (!out) return kIOReturnBadArgument;
    memcpy(out->bytes, address, sizeof(address));
    return kIOReturnSuccess;
  }

  IOReturn enable(IONetworkInterface *) override {
    enabled = true;
    link(gWifiOutput != nullptr && gWifiLink);
    return kIOReturnSuccess;
  }

  IOReturn disable(IONetworkInterface *) override {
    enabled = false;
    setLinkStatus(kIONetworkLinkValid, nullptr);
    return kIOReturnSuccess;
  }

  UInt32 outputPacket(mbuf_t packet, void *) override {
    int (*out)(mbuf_t) = gWifiOutput;
    if (out) return static_cast<UInt32>(out(packet));
    freePacket(packet);
    return ENOBUFS;
  }

  void link(bool up) {
    if (up) setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, linkSpeedBps);
    else setLinkStatus(kIONetworkLinkValid, nullptr);
  }

  void updateSpeed(uint64_t bps) {
    const uint64_t clamped = (bps > 54000000ULL) ? bps : 54000000ULL;
    if (clamped == linkSpeedBps) return;
    linkSpeedBps = clamped;
    if (enabled && gWifiLink) setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, linkSpeedBps);
  }

  ifnet_t bsdIfnet() const { return interface ? interface->getIfnet() : nullptr; }

  IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
  IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
  IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }
};

OSDefineMetaClassAndStructors(OrinWifiController, IOEthernetController)

static OrinWifiController *volatile gWifiController = nullptr;

extern "C" bool orin_wifi_controller_start(const uint8_t mac[6]) {
  if (gWifiController) return true;
  if (mac) memcpy(gInitialMac, mac, 6);
  const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IONetworkingFamily");
  if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) {
    orin_wifi_ctrl_state = -1;
    return false;
  }
  void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
  if (!handle) {
    orin_wifi_ctrl_state = -2;
    return false;
  }
  orin_wifi_ctrl_static_init();
  if (OSMetaClass::postModLoad(handle)) {
    orin_wifi_ctrl_state = -3;
    return false;
  }
  OrinWifiController *ctrl = OSTypeAlloc(OrinWifiController);
  IOService *parent = IOService::getResourceService();
  bool attached = false;
  if (!ctrl || !ctrl->init(nullptr) || !parent) orin_wifi_ctrl_state = -4;
  else if (!(attached = ctrl->attach(parent))) orin_wifi_ctrl_state = -5;
  else if (!ctrl->start(parent)) orin_wifi_ctrl_state = -6;
  else {
    ctrl->registerService();
    ctrl->retain();
    gWifiController = ctrl;
    orin_wifi_ctrl_state = 1;
  }
  if (orin_wifi_ctrl_state != 1) {
    if (attached) ctrl->detach(parent);
    IOLog("OrinWifiController: start failed (%d)\n", orin_wifi_ctrl_state);
    OSSafeReleaseNULL(ctrl);
    return false;
  }
  OSSafeReleaseNULL(ctrl);
  return true;
}

extern "C" bool orin_wifi_ctrl_attach(int (*output)(mbuf_t),
                                      int (*request)(unsigned long, void *),
                                      int (*kernelRequest)(unsigned long, void *, void *, uint32_t)) {
  OrinWifiController *ctrl = gWifiController;
  if (!ctrl || !output) return false;
  gWifiLink = false;
  gWifiRequest = request;
  gWifiKernelRequest = kernelRequest;
  gWifiOutput = output;
  if (ctrl->enabled) ctrl->link(false);
  return true;
}

extern "C" void orin_wifi_ctrl_link(bool up) {
  gWifiLink = up;
  OrinWifiController *ctrl = gWifiController;
  if (ctrl && ctrl->enabled) ctrl->link(up);
}

extern "C" void orin_wifi_ctrl_speed(uint64_t bps) {
  OrinWifiController *ctrl = gWifiController;
  if (ctrl) ctrl->updateSpeed(bps);
}

extern "C" ifnet_t orin_wifi_ctrl_ifnet(void) {
  OrinWifiController *ctrl = gWifiController;
  return ctrl ? ctrl->bsdIfnet() : nullptr;
}
