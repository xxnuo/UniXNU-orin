// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal macOS 27.3 CoreAudio AudioServerPlugIn for Jetson AGX Orin 64G.
// Exposes "Orin HDMI/DP Audio" (48 kHz, 2ch, 32-bit float -> 16-bit LPCM ring
// shared with the OrinHdaAudio IOService/IOUserClient). Returns zero-glitch
// silence when the kernel service is absent or has no HDMI/DP audio sink.
#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <math.h>
#include <os/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

#include "OrinHdaAudio.h"

enum {
    kPlugIn    = kAudioObjectPlugInObject,
    kDevice    = 2,
    kOutStream = 3,
    kVolume    = 4,
    kMute      = 5,
};

#define kDeviceUID      "OrinHdaAudioDevice"
#define kModelUID       "OrinHdaAudioModel"
#define kDeviceName     "Orin HDMI/DP Audio"
#define kManufacturer   "UniXNU"
#define kMinDb          (-60.0f)

static const Float64 kSampleRate = ORIN_AUDIO_RATE;

static AudioServerPlugInHostRef gHost;
static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static atomic_uint gRefs = 1;

static io_connect_t gConnect;
static OrinAudioControl *gControl;
static int16_t *gOutRing;
static UInt32 gZeroPeriod = ORIN_AUDIO_RING_FRAMES;
static UInt32 gIoUsers;
static Boolean gSilentFallback;
static uint64_t gFallbackAnchorHost;
static uint64_t gZeroOrigin;
static uint64_t gZeroSeed;
static Float64 gHostTicksPerFrame;

static _Atomic(Float32) gVolume = 1.0f;
static _Atomic(UInt32) gMuted = 0;

static void syncMutedState(void) {
    if (!gControl) return;
    if (atomic_load_explicit(&gMuted, memory_order_acquire))
        __atomic_or_fetch(&gControl->state, OrinAudioStateOutputMuted, __ATOMIC_ACQ_REL);
    else
        __atomic_and_fetch(&gControl->state, ~OrinAudioStateOutputMuted, __ATOMIC_ACQ_REL);
}

static int mapMemType(uint32_t type, void **out, mach_vm_size_t *outSize) {
    mach_vm_address_t addr = 0;
    mach_vm_size_t sz = 0;
    if (IOConnectMapMemory64(gConnect, type, mach_task_self(), &addr, &sz, kIOMapAnywhere) != kIOReturnSuccess) {
        return -1;
    }
    *out = (void *)(uintptr_t)addr;
    if (outSize) *outSize = sz;
    return 0;
}

static int connectService(void) {
    if (gControl) {
        syncMutedState();
        return 0;
    }
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(ORIN_AUDIO_CLASS));
    if (!svc) return -1;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &gConnect);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        gConnect = 0;
        return -1;
    }
    void *ctrl = NULL, *ring = NULL;
    mach_vm_size_t ctrlSz = 0, ringSz = 0;
    if (mapMemType(OrinAudioMemoryControl, &ctrl, &ctrlSz) ||
        mapMemType(OrinAudioMemoryOutput, &ring, &ringSz) ||
        ctrlSz < ORIN_AUDIO_CTRL_BYTES || ringSz < ORIN_AUDIO_RING_BYTES) {
        IOServiceClose(gConnect);
        gConnect = 0;
        return -1;
    }
    OrinAudioControl *c = ctrl;
    if (c->magic != ORIN_AUDIO_MAGIC || c->version != ORIN_AUDIO_VERSION ||
        c->ring_frames != ORIN_AUDIO_RING_FRAMES) {
        IOServiceClose(gConnect);
        gConnect = 0;
        return -1;
    }
    gControl = c;
    gOutRing = ring;
    gZeroPeriod = c->zero_period_frames ? c->zero_period_frames : ORIN_AUDIO_RING_FRAMES;
    if (c->ticks_per_frame_q32) {
        gHostTicksPerFrame = (Float64)c->ticks_per_frame_q32 / 4294967296.0;
    }
    gSilentFallback = false;
    syncMutedState();
    return 0;
}

static kern_return_t callKernel(uint32_t selector) {
    return gConnect ? IOConnectCallScalarMethod(gConnect, selector, NULL, 0, NULL, NULL) : KERN_FAILURE;
}

static AudioStreamBasicDescription outputFormat(void) {
    AudioStreamBasicDescription f;
    memset(&f, 0, sizeof(f));
    f.mSampleRate = kSampleRate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    f.mBytesPerPacket = 4u * ORIN_AUDIO_CHANNELS;
    f.mFramesPerPacket = 1u;
    f.mBytesPerFrame = 4u * ORIN_AUDIO_CHANNELS;
    f.mChannelsPerFrame = ORIN_AUDIO_CHANNELS;
    f.mBitsPerChannel = 32u;
    return f;
}

static Float32 scalarToDb(Float32 s) {
    if (s <= 0.0f) return kMinDb;
    if (s >= 1.0f) return 0.0f;
    return kMinDb * (1.0f - s);
}

static Float32 dbToScalar(Float32 db) {
    if (db <= kMinDb) return 0.0f;
    if (db >= 0.0f) return 1.0f;
    return 1.0f - (db / kMinDb);
}

static Float32 currentGain(void) {
    if (atomic_load_explicit(&gMuted, memory_order_acquire)) return 0.0f;
    Float32 s = atomic_load_explicit(&gVolume, memory_order_acquire);
    return (s <= 0.0f) ? 0.0f : powf(10.0f, scalarToDb(s) / 20.0f);
}

static int16_t floatToPcm16(Float32 x) {
    if (!isfinite(x)) return 0;
    if (x > 1.0f) x = 1.0f;
    if (x < -1.0f) x = -1.0f;
    long v = lrintf(x * 32767.0f);
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    return (int16_t)v;
}

#define REPLY(type, value)                                                    \
    do {                                                                      \
        if (inDataSize < sizeof(type)) return kAudioHardwareBadPropertySizeError; \
        *(type *)outData = (value);                                           \
        *outDataSize = (UInt32)sizeof(type);                                  \
        return 0;                                                             \
    } while (0)
#define REPLY_STR(text) REPLY(CFStringRef, CFSTR(text))

static UInt32 outputLatencyFrames(void) {
    return (gControl && gControl->latency_frames) ? gControl->latency_frames : ORIN_AUDIO_LATENCY_FRAMES;
}

static UInt32 outputSafetyOffsetFrames(void) {
    return (gControl && gControl->lead_frames) ? gControl->lead_frames : ORIN_AUDIO_LEAD_FRAMES;
}

static OrinAudioDiag *diagPage(void) {
    return gControl ? (OrinAudioDiag *)((uint8_t *)gControl + ORIN_AUDIO_DIAG_OFFSET) : NULL;
}

static HRESULT QueryInterface(void *self, REFIID uuid, LPVOID *out);
static ULONG AddRef(void *self) { (void)self; return atomic_fetch_add(&gRefs, 1) + 1; }
static ULONG Release(void *self) {
    (void)self;
    UInt32 r = atomic_load(&gRefs);
    if (r) r = atomic_fetch_sub(&gRefs, 1) - 1;
    return r;
}

static OSStatus Initialize(AudioServerPlugInDriverRef d, AudioServerPlugInHostRef host) {
    (void)d;
    gHost = host;
    pthread_mutex_lock(&gLock);
    const int rc = connectService();
    if (rc != 0) {
        gSilentFallback = true;
        gFallbackAnchorHost = mach_absolute_time();
    } else if (diagPage()) {
        diagPage()->loads += 1;
        diagPage()->volume_milli = (UInt32)(atomic_load(&gVolume) * 1000.0f);
    }
    pthread_mutex_unlock(&gLock);
    os_log_error(OS_LOG_DEFAULT, "OrinAudio: initialized (service %{public}s)",
                 rc == 0 ? "connected" : "absent, silent fallback");
    return 0;
}

static OSStatus CreateDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc,
                             const AudioServerPlugInClientInfo *c, AudioObjectID *o) {
    (void)d; (void)desc; (void)c; (void)o;
    return kAudioHardwareUnsupportedOperationError;
}
static OSStatus DestroyDevice(AudioServerPlugInDriverRef d, AudioObjectID o) {
    (void)d; (void)o;
    return kAudioHardwareUnsupportedOperationError;
}
static OSStatus AddDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID o,
                                const AudioServerPlugInClientInfo *c) {
    (void)d; (void)o; (void)c;
    return 0;
}
static OSStatus RemoveDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID o,
                                   const AudioServerPlugInClientInfo *c) {
    (void)d; (void)o; (void)c;
    return 0;
}
static OSStatus PerformDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID o,
                                                 UInt64 a, void *i) {
    (void)d; (void)o; (void)a; (void)i;
    return 0;
}
static OSStatus AbortDeviceConfigurationChange(AudioServerPlugInDriverRef d, AudioObjectID o,
                                               UInt64 a, void *i) {
    (void)d; (void)o; (void)a; (void)i;
    return 0;
}

static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid,
                                const AudioObjectPropertyAddress *a, UInt32 qs, const void *q,
                                UInt32 inDataSize, UInt32 *outDataSize, void *outData);

static OSStatus GetPropertyDataSize(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid,
                                    const AudioObjectPropertyAddress *a, UInt32 qs, const void *q,
                                    UInt32 *size) {
    UInt8 scratch[512];
    UInt32 written = 0;
    const OSStatus r = GetPropertyData(d, o, pid, a, qs, q, (UInt32)sizeof(scratch), &written, scratch);
    if (r == 0) *size = written;
    return r;
}

static Boolean HasProperty(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid,
                           const AudioObjectPropertyAddress *a) {
    UInt32 sz = 0;
    return GetPropertyDataSize(d, o, pid, a, 0, NULL, &sz) == 0;
}

static OSStatus IsPropertySettable(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid,
                                   const AudioObjectPropertyAddress *a, Boolean *out) {
    *out = (o == kVolume && (a->mSelector == kAudioLevelControlPropertyScalarValue ||
                             a->mSelector == kAudioLevelControlPropertyDecibelValue)) ||
           (o == kMute && a->mSelector == kAudioBooleanControlPropertyValue) ||
           (o == kOutStream && (a->mSelector == kAudioStreamPropertyVirtualFormat ||
                                a->mSelector == kAudioStreamPropertyPhysicalFormat ||
                                a->mSelector == kAudioStreamPropertyIsActive)) ||
           (o == kDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate);
    return HasProperty(d, o, pid, a) ? 0 : kAudioHardwareUnknownPropertyError;
}

static OSStatus SetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid,
                                const AudioObjectPropertyAddress *a, UInt32 qs, const void *q,
                                UInt32 size, const void *data) {
    (void)d; (void)pid; (void)qs; (void)q;
    if (!data) return kAudioHardwareBadPropertySizeError;
    if (o == kVolume && size >= sizeof(Float32)) {
        Float32 v = *(const Float32 *)data;
        if (!isfinite(v)) return kAudioHardwareIllegalOperationError;
        if (a->mSelector == kAudioLevelControlPropertyDecibelValue) v = dbToScalar(v);
        else if (a->mSelector != kAudioLevelControlPropertyScalarValue) return kAudioHardwareUnknownPropertyError;
        v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
        atomic_store_explicit(&gVolume, v, memory_order_release);
        if (diagPage()) {
            diagPage()->volume_milli = (UInt32)(v * 1000.0f);
            diagPage()->volume_sets += 1;
        }
        if (gHost) {
            AudioObjectPropertyAddress changed[2] = {
                {kAudioLevelControlPropertyScalarValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
                {kAudioLevelControlPropertyDecibelValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
            };
            gHost->PropertiesChanged(gHost, kVolume, 2, changed);
        }
        return 0;
    }
    if (o == kMute) {
        if (a->mSelector != kAudioBooleanControlPropertyValue) return kAudioHardwareUnknownPropertyError;
        if (size < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
        const UInt32 muted = (*(const UInt32 *)data) ? 1u : 0u;
        const UInt32 prev = atomic_exchange_explicit(&gMuted, muted, memory_order_acq_rel);
        syncMutedState();
        if (prev != muted && gHost) {
            AudioObjectPropertyAddress changed = {
                kAudioBooleanControlPropertyValue, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain,
            };
            gHost->PropertiesChanged(gHost, kMute, 1, &changed);
        }
        return 0;
    }
    if (o == kOutStream && (a->mSelector == kAudioStreamPropertyVirtualFormat ||
                            a->mSelector == kAudioStreamPropertyPhysicalFormat)) {
        const AudioStreamBasicDescription *f = data;
        return (size >= sizeof(*f) && f->mSampleRate == kSampleRate && f->mChannelsPerFrame == ORIN_AUDIO_CHANNELS)
                   ? 0 : kAudioDeviceUnsupportedFormatError;
    }
    if (o == kDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate) {
        return (size >= sizeof(Float64) && *(const Float64 *)data == kSampleRate)
                   ? 0 : kAudioDeviceUnsupportedFormatError;
    }
    if (o == kOutStream && a->mSelector == kAudioStreamPropertyIsActive) {
        return (size >= sizeof(UInt32)) ? 0 : kAudioHardwareBadPropertySizeError;
    }
    return kAudioHardwareUnknownPropertyError;
}

static UInt32 deviceObjects(AudioObjectPropertyScope scope, AudioObjectID *list) {
    UInt32 n = 0;
    if (scope != kAudioObjectPropertyScopeInput) {
        list[n++] = kOutStream;
        list[n++] = kVolume;
        list[n++] = kMute;
    }
    return n;
}

static OSStatus GetPropertyData(AudioServerPlugInDriverRef d, AudioObjectID o, pid_t pid,
                                const AudioObjectPropertyAddress *a, UInt32 qs, const void *q,
                                UInt32 inDataSize, UInt32 *outDataSize, void *outData) {
    (void)d; (void)pid;
    const AudioObjectPropertySelector s = a->mSelector;
    if (o <= kMute && (s == kAudioObjectPropertyCustomPropertyInfoList ||
                       (o == kPlugIn && (s == kAudioPlugInPropertyBoxList || s == kAudioPlugInPropertyClockDeviceList)) ||
                       (o == kOutStream && s == 'taps'))) {
        *outDataSize = 0;
        return 0;
    }
    switch (o) {
    case kPlugIn:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioPlugInClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kAudioObjectUnknown);
        case kAudioObjectPropertyManufacturer: REPLY_STR(kManufacturer);
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList: {
            if (inDataSize < sizeof(AudioObjectID)) { *outDataSize = 0; return 0; }
            ((AudioObjectID *)outData)[0] = kDevice;
            *outDataSize = (UInt32)sizeof(AudioObjectID);
            return 0;
        }
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            CFStringRef uid = qs >= sizeof(CFStringRef) ? *(const CFStringRef *)q : NULL;
            REPLY(AudioObjectID, (uid && CFStringCompare(uid, CFSTR(kDeviceUID), 0) == kCFCompareEqualTo)
                                     ? kDevice : kAudioObjectUnknown);
        }
        case kAudioPlugInPropertyResourceBundle: REPLY_STR("");
        default: break;
        }
        break;
    case kDevice:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kPlugIn);
        case kAudioObjectPropertyName: REPLY_STR(kDeviceName);
        case kAudioObjectPropertyManufacturer: REPLY_STR(kManufacturer);
        case kAudioDevicePropertyDeviceUID: REPLY_STR(kDeviceUID);
        case kAudioDevicePropertyModelUID: REPLY_STR(kModelUID);
        case kAudioObjectPropertyModelName: REPLY_STR(kDeviceName);
        case kAudioObjectPropertySerialNumber: REPLY_STR("0001");
        case kAudioObjectPropertyFirmwareVersion: REPLY_STR("1.0");
        case kAudioObjectPropertyIdentify: REPLY(UInt32, 0);
        case 'accs': REPLY(UInt32, 0);
        case 'auto': REPLY(UInt32, 0);
        case kAudioObjectPropertyElementName: REPLY_STR("");
        case kAudioDevicePropertyConfigurationApplication: REPLY_STR("com.apple.Preferences");
        /* macOS 27.3 routing accepts Thunderbolt transport without USB lcID or Apple port descriptors. */
        case kAudioDevicePropertyTransportType: REPLY(UInt32, kAudioDeviceTransportTypeThunderbolt);
        case kAudioDevicePropertyRelatedDevices: REPLY(AudioObjectID, kDevice);
        case kAudioDevicePropertyClockDomain: REPLY(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive: REPLY(UInt32, 1);
        case kAudioDevicePropertyDeviceIsRunning: REPLY(UInt32, gIoUsers > 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice: REPLY(UInt32, a->mScope != kAudioObjectPropertyScopeInput);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: REPLY(UInt32, a->mScope != kAudioObjectPropertyScopeInput);
        case kAudioDevicePropertyLatency:
            REPLY(UInt32, a->mScope == kAudioObjectPropertyScopeInput ? 0u : outputLatencyFrames());
        case kAudioDevicePropertySafetyOffset:
            REPLY(UInt32, a->mScope == kAudioObjectPropertyScopeInput ? 0u : outputSafetyOffsetFrames());
        case kAudioDevicePropertyNominalSampleRate: REPLY(Float64, kSampleRate);
        case kAudioDevicePropertyAvailableNominalSampleRates:
            REPLY(AudioValueRange, ((AudioValueRange){kSampleRate, kSampleRate}));
        case kAudioDevicePropertyIsHidden: REPLY(UInt32, 0);
        case kAudioDevicePropertyZeroTimeStampPeriod: REPLY(UInt32, gZeroPeriod);
        case kAudioDevicePropertyClockIsStable: REPLY(UInt32, 1);
        case kAudioDevicePropertyClockAlgorithm: REPLY(UInt32, kAudioDeviceClockAlgorithmRaw);
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            if (inDataSize < 2u * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            ((UInt32 *)outData)[0] = 1u;
            ((UInt32 *)outData)[1] = 2u;
            *outDataSize = (UInt32)(2u * sizeof(UInt32));
            return 0;
        }
        case kAudioDevicePropertyPreferredChannelLayout: {
            if (a->mScope == kAudioObjectPropertyScopeInput) { *outDataSize = 0; return 0; }
            const UInt32 bytes = (UInt32)(offsetof(AudioChannelLayout, mChannelDescriptions) +
                                          ORIN_AUDIO_CHANNELS * sizeof(AudioChannelDescription));
            if (inDataSize < bytes) return kAudioHardwareBadPropertySizeError;
            AudioChannelLayout *l = outData;
            memset(l, 0, bytes);
            l->mChannelLayoutTag = kAudioChannelLayoutTag_UseChannelDescriptions;
            l->mNumberChannelDescriptions = ORIN_AUDIO_CHANNELS;
            l->mChannelDescriptions[0].mChannelLabel = kAudioChannelLabel_Left;
            l->mChannelDescriptions[1].mChannelLabel = kAudioChannelLabel_Right;
            *outDataSize = bytes;
            return 0;
        }
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
        case kAudioObjectPropertyControlList: {
            AudioObjectID list[3];
            const UInt32 n = deviceObjects(a->mScope, list);
            UInt32 out = 0;
            for (UInt32 i = 0; i < n; ++i) {
                const Boolean isCtl = (list[i] == kVolume || list[i] == kMute);
                if (s == kAudioDevicePropertyStreams && isCtl) continue;
                if (s == kAudioObjectPropertyControlList && !isCtl) continue;
                if ((out + 1u) * sizeof(AudioObjectID) > inDataSize) break;
                ((AudioObjectID *)outData)[out++] = list[i];
            }
            *outDataSize = out * (UInt32)sizeof(AudioObjectID);
            return 0;
        }
        default: break;
        }
        break;
    case kOutStream:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioStreamClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyName: REPLY_STR(kDeviceName);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioStreamPropertyIsActive: REPLY(UInt32, 1);
        case kAudioStreamPropertyDirection: REPLY(UInt32, 0); /* output */
        case kAudioStreamPropertyTerminalType: REPLY(UInt32, kAudioStreamTerminalTypeSpeaker);
        case kAudioStreamPropertyStartingChannel: REPLY(UInt32, 1);
        case kAudioStreamPropertyLatency: REPLY(UInt32, 0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            REPLY(AudioStreamBasicDescription, outputFormat());
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            AudioStreamRangedDescription r = {outputFormat(), {kSampleRate, kSampleRate}};
            REPLY(AudioStreamRangedDescription, r);
        }
        default: break;
        }
        break;
    case kVolume:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioLevelControlClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioVolumeControlClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeOutput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kAudioLevelControlPropertyScalarValue: REPLY(Float32, atomic_load(&gVolume));
        case kAudioLevelControlPropertyDecibelValue: REPLY(Float32, scalarToDb(atomic_load(&gVolume)));
        case kAudioLevelControlPropertyDecibelRange: REPLY(AudioValueRange, ((AudioValueRange){kMinDb, 0.0}));
        case kAudioLevelControlPropertyConvertScalarToDecibels:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = scalarToDb(*(Float32 *)outData);
            *outDataSize = (UInt32)sizeof(Float32);
            return 0;
        case kAudioLevelControlPropertyConvertDecibelsToScalar:
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            *(Float32 *)outData = dbToScalar(*(Float32 *)outData);
            *outDataSize = (UInt32)sizeof(Float32);
            return 0;
        default: break;
        }
        break;
    case kMute:
        switch (s) {
        case kAudioObjectPropertyBaseClass: REPLY(AudioClassID, kAudioBooleanControlClassID);
        case kAudioObjectPropertyClass: REPLY(AudioClassID, kAudioMuteControlClassID);
        case kAudioObjectPropertyOwner: REPLY(AudioObjectID, kDevice);
        case kAudioObjectPropertyOwnedObjects: *outDataSize = 0; return 0;
        case kAudioControlPropertyScope: REPLY(AudioObjectPropertyScope, kAudioObjectPropertyScopeOutput);
        case kAudioControlPropertyElement: REPLY(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
        case kAudioBooleanControlPropertyValue: REPLY(UInt32, atomic_load_explicit(&gMuted, memory_order_acquire));
        default: break;
        }
        break;
    default:
        return kAudioHardwareBadObjectError;
    }

    OrinAudioDiag *diag = diagPage();
    if (diag && diag->unknown_count < ORIN_AUDIO_DIAG_SLOTS) {
        const UInt32 idx = diag->unknown_count++;
        diag->unknown_selector[idx] = s;
        diag->unknown_where[idx] = ((UInt32)o << 24) | (a->mScope >> 24);
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus StartIO(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client) {
    (void)d; (void)client;
    if (o != kDevice) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    if (gIoUsers == 0) {
        if (connectService() == 0 && callKernel(OrinAudioStartOutput) == KERN_SUCCESS) {
            gSilentFallback = false;
            const uint64_t host = mach_absolute_time();
            const uint64_t anchor = gControl->out_anchor_host;
            gZeroOrigin = host > anchor ? (uint64_t)((Float64)(host - anchor) / gHostTicksPerFrame) : 0ULL;
        } else {
            /* Graceful silent fallback when OrinHdaAudio is absent or unavailable. */
            gSilentFallback = true;
            gFallbackAnchorHost = mach_absolute_time();
            gZeroOrigin = 0ULL;
        }
        gZeroSeed++;
    }
    gIoUsers++;
    pthread_mutex_unlock(&gLock);
    return 0;
}

static OSStatus StopIO(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client) {
    (void)d; (void)client;
    if (o != kDevice) return kAudioHardwareBadObjectError;
    pthread_mutex_lock(&gLock);
    if (gIoUsers && --gIoUsers == 0) {
        if (!gSilentFallback && gConnect) {
            (void)callKernel(OrinAudioStopOutput);
        }
    }
    pthread_mutex_unlock(&gLock);
    return 0;
}

static OSStatus GetZeroTimeStamp(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client,
                                 Float64 *sampleTime, UInt64 *hostTime, UInt64 *seed) {
    (void)d; (void)o; (void)client;
    uint64_t anchor = gFallbackAnchorHost;
    if (!gSilentFallback && gControl) {
        uint32_t seq;
        do {
            seq = gControl->out_seq;
            anchor = gControl->out_anchor_host;
        } while ((seq & 1u) || seq != gControl->out_seq);
    }
    const uint64_t now = mach_absolute_time();
    const Float64 period = gHostTicksPerFrame * (Float64)gZeroPeriod;
    const uint64_t origin = anchor + (uint64_t)((Float64)gZeroOrigin * gHostTicksPerFrame);
    const uint64_t index = now > origin ? (uint64_t)((Float64)(now - origin) / period) : 0ULL;
    *sampleTime = (Float64)(gZeroOrigin + index * gZeroPeriod);
    *hostTime = origin + (uint64_t)((Float64)index * period);
    *seed = gZeroSeed;
    return 0;
}

static OSStatus WillDoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client,
                                  UInt32 op, Boolean *will, Boolean *inPlace) {
    (void)d; (void)o; (void)client;
    *will = (op == kAudioServerPlugInIOOperationWriteMix);
    *inPlace = true;
    return 0;
}

static OSStatus BeginIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client,
                                 UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info) {
    (void)d; (void)o; (void)client; (void)op; (void)frames; (void)info;
    return 0;
}

static OSStatus DoIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, AudioObjectID stream,
                              UInt32 client, UInt32 op, UInt32 frames,
                              const AudioServerPlugInIOCycleInfo *info, void *main, void *secondary) {
    (void)d; (void)o; (void)client; (void)secondary;
    if (op != kAudioServerPlugInIOOperationWriteMix || stream != kOutStream) return 0;
    if (gSilentFallback || !gControl || !gOutRing || !main || !info) return 0;

    const Float32 *src = main;
    uint64_t t = (uint64_t)info->mOutputTime.mSampleTime;
    const Float32 targetGain = currentGain();
    __atomic_store_n(&gControl->volume_gain_q24, (uint32_t)(targetGain * (1u << 24)), __ATOMIC_RELEASE);

    static _Thread_local Float32 prevGain = -1.0f;
    if (prevGain < 0.0f) prevGain = targetGain;
    const Float32 startGain = prevGain;
    prevGain = (frames >= 480u) ? targetGain
                                : (startGain + (targetGain - startGain) * (Float32)frames / 480.0f);

    OrinAudioDiag *diag = diagPage();
    if (diag) {
        Float32 peak = 0.0f;
        for (UInt32 i = 0; i < ORIN_AUDIO_CHANNELS * frames; ++i) {
            const Float32 a = fabsf(src[i]);
            if (a > peak) peak = a;
        }
        const UInt32 p = (UInt32)(fminf(peak, 1.0f) * 32767.0f);
        if (p > diag->mix_peak) diag->mix_peak = p;
        diag->io_frames = frames;
        diag->writes += 1;
        diag->frames_total += frames;
        const uint64_t written = gControl->out_written;
        if (t < written) {
            diag->overlaps += 1;
            if ((written - t) > diag->overlap_max) diag->overlap_max = (uint32_t)(written - t);
        }
    }

    const uint64_t consumed = __atomic_load_n(&gControl->out_consumed, __ATOMIC_ACQUIRE);
    uint32_t dropped = 0;
    for (UInt32 i = 0; i < frames; ++i, ++t) {
        if (t < consumed) {
            dropped++;
            continue;
        }
        const Float32 ramp = (Float32)(i + 1u) / 480.0f;
        const Float32 g = (ramp >= 1.0f) ? targetGain : (startGain + (targetGain - startGain) * ramp);
        int16_t *dst = gOutRing + ORIN_AUDIO_CHANNELS * (t % ORIN_AUDIO_RING_FRAMES);
        /* Additive mix so a silent IO context does not clobber active audio; kernel zeroes consumed slots. */
        const Float32 l = (Float32)dst[0] / 32767.0f + src[2u * i] * g;
        const Float32 r = (Float32)dst[1] / 32767.0f + src[2u * i + 1u] * g;
        dst[0] = floatToPcm16(l);
        dst[1] = floatToPcm16(r);
    }
    if (dropped) gControl->out_late_drops = gControl->out_late_drops + dropped;
    if (t > gControl->out_written) __atomic_store_n(&gControl->out_written, t, __ATOMIC_RELEASE);
    gControl->out_written_host = mach_absolute_time();
    return 0;
}

static OSStatus EndIOOperation(AudioServerPlugInDriverRef d, AudioObjectID o, UInt32 client,
                               UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo *info) {
    (void)d; (void)o; (void)client; (void)op; (void)frames; (void)info;
    return 0;
}

static AudioServerPlugInDriverInterface gInterface = {
    NULL, QueryInterface, AddRef, Release, Initialize, CreateDevice, DestroyDevice,
    AddDeviceClient, RemoveDeviceClient, PerformDeviceConfigurationChange,
    AbortDeviceConfigurationChange, HasProperty, IsPropertySettable,
    GetPropertyDataSize, GetPropertyData, SetPropertyData, StartIO, StopIO,
    GetZeroTimeStamp, WillDoIOOperation, BeginIOOperation, DoIOOperation, EndIOOperation,
};
static AudioServerPlugInDriverInterface *gInterfacePtr = &gInterface;

static HRESULT QueryInterface(void *self, REFIID uuid, LPVOID *out) {
    CFUUIDRef req = CFUUIDCreateFromUUIDBytes(NULL, uuid);
    HRESULT r = E_NOINTERFACE;
    if (CFEqual(req, IUnknownUUID) || CFEqual(req, kAudioServerPlugInDriverInterfaceUUID)) {
        AddRef(self);
        *out = &gInterfacePtr;
        r = S_OK;
    }
    CFRelease(req);
    return r;
}

__attribute__((visibility("default")))
void *OrinAudio_Create(CFAllocatorRef allocator, CFUUIDRef type) {
    (void)allocator;
    if (!CFEqual(type, kAudioServerPlugInTypeUUID)) return NULL;
    if (gHostTicksPerFrame == 0.0) {
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        gHostTicksPerFrame = (1e9 / kSampleRate) * (Float64)tb.denom / (Float64)tb.numer;
    }
    return &gInterfacePtr;
}
