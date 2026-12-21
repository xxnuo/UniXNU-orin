// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure IOEthernetController (en0) for Jetson AGX Orin 64G (macos-27.3-26C5035r),
// validated against net-ether-26C5035r.json and gated by boot-arg ethernet=1.
//
// IOTimeSyncClockManager derives its TimeSync clock identifier once from a
// built-in IOEthernetInterface MAC; without one, clocksyncd stalls and
// WindowServer waits on it. No Wi-Fi, AWDL, or IO80211 overrides are used here.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSMetaClass.h>
#include <pexpert/pexpert.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"
#define __PRIVATE_SPI__
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#include <IOKit/network/IOOutputQueue.h>
#pragma clang diagnostic pop

static_assert(sizeof(IOEthernetController) == ORIN_ETHERNET_CONTROLLER_SIZE,
              "IOEthernetController size matches 26C5035r collection");
static_assert(sizeof(IOEthernetInterface) == ORIN_ETHERNET_INTERFACE_SIZE,
              "IOEthernetInterface size matches 26C5035r collection");

extern kmod_info_t g_kernel_kmod_info;
extern "C" void orin_ethernet_static_init(void) __asm__("__GLOBAL__sub_I_OrinEthernet.cpp");
extern "C" volatile int orin_ethernet_state = 0;
extern "C" volatile uint32_t orin_ethernet_enabled = 0;
extern "C" volatile uint64_t orin_ethernet_tx_dropped = 0;

namespace {

constexpr UInt64 kLinkSpeedBps = 1000ULL * 1000ULL * 1000ULL;

void deriveMacAddress(uint8_t mac[6]) {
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

} // namespace

class OrinEthernet : public IOEthernetController {
    OSDeclareDefaultStructors(OrinEthernet)
    IOEthernetInterface *interface = nullptr;
    const IONetworkMedium *medium = nullptr;
    uint8_t address[6] = {};

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }
    IOReturn getHardwareAddress(IOEthernetAddress *out) override {
        if (!out) return kIOReturnBadArgument;
        memcpy(out->bytes, address, sizeof(address));
        return kIOReturnSuccess;
    }
    IOReturn enable(IONetworkInterface *) override {
        __atomic_store_n(&orin_ethernet_enabled, 1u, __ATOMIC_RELEASE);
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, kLinkSpeedBps);
        return kIOReturnSuccess;
    }
    IOReturn disable(IONetworkInterface *) override {
        __atomic_store_n(&orin_ethernet_enabled, 0u, __ATOMIC_RELEASE);
        setLinkStatus(kIONetworkLinkValid, nullptr);
        return kIOReturnSuccess;
    }
    UInt32 outputPacket(mbuf_t packet, void *) override {
        if (packet) {
            __atomic_fetch_add(&orin_ethernet_tx_dropped, 1ULL, __ATOMIC_RELAXED);
            freePacket(packet);
        }
        return kIOReturnOutputSuccess;
    }
    IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }
};

OSDefineMetaClassAndStructors(OrinEthernet, IOEthernetController)

extern "C" IOService *volatile orin_ethernet_controller = nullptr;

bool OrinEthernet::start(IOService *provider) {
    if (!IOEthernetController::start(provider)) return false;
    deriveMacAddress(address);
    OSDictionary *media = OSDictionary::withCapacity(1);
    IONetworkMedium *auto1g = IONetworkMedium::medium(
        IOMediumType(kIOMediumEthernetAuto) | IOMediumType(kIOMediumOptionFullDuplex),
        kLinkSpeedBps);
    const bool ok = media && auto1g && IONetworkMedium::addMedium(media, auto1g) && publishMediumDictionary(media);
    medium = ok ? IONetworkMedium::getMediumWithType(getMediumDictionary(), auto1g->getType()) : nullptr;
    OSSafeReleaseNULL(auto1g);
    OSSafeReleaseNULL(media);
    if (!ok || !medium || !setSelectedMedium(medium)) return false;
    setProperty("IOBuiltin", true);
    if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&interface), false)) return false;
    interface->setProperty("IOBuiltin", true);
    interface->registerService();
    kprintf("OrinEthernet: en0 ready (1 Gbps), MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
            address[0], address[1], address[2], address[3], address[4], address[5]);
    return true;
}

void OrinEthernet::stop(IOService *provider) {
    __atomic_store_n(&orin_ethernet_enabled, 0u, __ATOMIC_RELEASE);
    if (interface) {
        detachInterface(interface);
        OSSafeReleaseNULL(interface);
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
        IOLog("OrinEthernet: not started (%d)\n", orin_ethernet_state);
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
