#include "Transport.h"

#include <CoreAudio/AudioHardware.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum {
    kMicrophone = 2,
    kMicrophoneStream,
    kFeeder,
    kFeederStream
};

typedef struct RunningClient {
    UInt32 id;
    UInt32 starts;
    struct RunningClient *next;
} RunningClient;

typedef struct {
    AudioObjectID id;
    AudioObjectID stream;
    bool input;
    _Atomic bool running;
    RunningClient *clients;
} Device;

static Device gMicrophone = { .id = kMicrophone, .stream = kMicrophoneStream, .input = true };
static Device gFeeder = { .id = kFeeder, .stream = kFeederStream };
static pthread_mutex_t gLifecycle = PTHREAD_MUTEX_INITIALIZER;
static bool gInitialized;
static _Atomic ULONG gReferences;
static AudioServerPlugInDriverInterface *gDriver;

static const AudioStreamBasicDescription kFormat = {
    .mSampleRate = kRadioMicRate,
    .mFormatID = kAudioFormatLinearPCM,
    .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
    .mBytesPerPacket = kRadioMicChannels * sizeof(Float32),
    .mFramesPerPacket = 1,
    .mBytesPerFrame = kRadioMicChannels * sizeof(Float32),
    .mChannelsPerFrame = kRadioMicChannels,
    .mBitsPerChannel = 8 * sizeof(Float32)
};

static Device *GetDevice(AudioObjectID id)
{
    switch (id) {
        case kMicrophone: return &gMicrophone;
        case kFeeder: return &gFeeder;
        default: return NULL;
    }
}

static Device *GetStreamDevice(AudioObjectID id)
{
    switch (id) {
        case kMicrophoneStream: return &gMicrophone;
        case kFeederStream: return &gFeeder;
        default: return NULL;
    }
}

static CFStringRef DeviceUID(const Device *device)
{
    return device->input ? CFSTR("local.radiomic.microphone") : CFSTR("local.radiomic.feeder");
}

static ULONG STDMETHODCALLTYPE AddRef(void *driver)
{
    return driver == &gDriver ? atomic_fetch_add(&gReferences, 1) + 1 : 0;
}

static ULONG STDMETHODCALLTYPE Release(void *driver)
{
    return driver == &gDriver ? atomic_fetch_sub(&gReferences, 1) - 1 : 0;
}

static HRESULT STDMETHODCALLTYPE QueryInterface(void *driver, REFIID uuid, LPVOID *out)
{
    if (driver != &gDriver || !out)
        return E_POINTER;

    *out = NULL;
    CFUUIDBytes audioDriverUUID = CFUUIDGetUUIDBytes(kAudioServerPlugInDriverInterfaceUUID);
    CFUUIDBytes unknownUUID = CFUUIDGetUUIDBytes(IUnknownUUID);
    if (memcmp(&uuid, &audioDriverUUID, sizeof(uuid)) != 0 &&
        memcmp(&uuid, &unknownUUID, sizeof(uuid)) != 0)
        return E_NOINTERFACE;

    *out = &gDriver;
    AddRef(driver);
    return S_OK;
}

static OSStatus STDMETHODCALLTYPE Initialize(AudioServerPlugInDriverRef driver,
                                             AudioServerPlugInHostRef host)
{
    (void)host;
    if (driver != &gDriver)
        return kAudioHardwareBadObjectError;

    pthread_mutex_lock(&gLifecycle);
    OSStatus result = gInitialized ? noErr : TransportInitialize();
    gInitialized = result == noErr;
    pthread_mutex_unlock(&gLifecycle);
    return result;
}

static OSStatus STDMETHODCALLTYPE CreateDevice(AudioServerPlugInDriverRef driver,
                                               CFDictionaryRef description,
                                               const AudioServerPlugInClientInfo *client,
                                               AudioObjectID *out)
{
    (void)driver;
    (void)description;
    (void)client;
    *out = kAudioObjectUnknown;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus STDMETHODCALLTYPE DestroyDevice(AudioServerPlugInDriverRef driver, AudioObjectID id)
{
    (void)driver;
    (void)id;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus STDMETHODCALLTYPE AddDeviceClient(AudioServerPlugInDriverRef driver,
                                                  AudioObjectID id,
                                                  const AudioServerPlugInClientInfo *client)
{
    (void)client;
    return driver == &gDriver && GetDevice(id) ? noErr : kAudioHardwareBadObjectError;
}

static RunningClient **FindClient(Device *device, UInt32 id)
{
    RunningClient **cursor = &device->clients;
    while (*cursor && (*cursor)->id != id)
        cursor = &(*cursor)->next;
    return cursor;
}

static void PublishClientChange(Device *device)
{
    bool running = device->clients != NULL;
    atomic_store(&device->running, running);
    if (!device->input)
        TransportSetFeederRunning(running);
}

static OSStatus STDMETHODCALLTYPE StartIO(AudioServerPlugInDriverRef driver, AudioObjectID id,
                                          UInt32 clientID)
{
    Device *device = GetDevice(id);
    if (driver != &gDriver || !device)
        return kAudioHardwareBadObjectError;

    OSStatus result = noErr;
    pthread_mutex_lock(&gLifecycle);
    RunningClient **client = FindClient(device, clientID);
    if (*client) {
        if ((*client)->starts == UINT32_MAX)
            result = kAudioHardwareIllegalOperationError;
        else
            ++(*client)->starts;
    } else {
        *client = malloc(sizeof(**client));
        if (*client) {
            **client = (RunningClient){ .id = clientID, .starts = 1 };
            PublishClientChange(device);
        } else {
            result = kAudioHardwareUnspecifiedError;
        }
    }
    pthread_mutex_unlock(&gLifecycle);
    return result;
}

static OSStatus EndClientIO(AudioServerPlugInDriverRef driver, AudioObjectID id, UInt32 clientID,
                            bool remove)
{
    Device *device = GetDevice(id);
    if (driver != &gDriver || !device)
        return kAudioHardwareBadObjectError;

    pthread_mutex_lock(&gLifecycle);
    RunningClient **cursor = FindClient(device, clientID);
    RunningClient *client = *cursor;
    if (client && (remove || --client->starts == 0)) {
        *cursor = client->next;
        PublishClientChange(device);
        free(client);
    }
    pthread_mutex_unlock(&gLifecycle);
    return noErr;
}

static OSStatus STDMETHODCALLTYPE StopIO(AudioServerPlugInDriverRef driver, AudioObjectID id,
                                         UInt32 clientID)
{
    return EndClientIO(driver, id, clientID, false);
}

static OSStatus STDMETHODCALLTYPE RemoveDeviceClient(AudioServerPlugInDriverRef driver,
                                                     AudioObjectID id,
                                                     const AudioServerPlugInClientInfo *client)
{
    return EndClientIO(driver, id, client->mClientID, true);
}

static OSStatus STDMETHODCALLTYPE ConfigurationChange(AudioServerPlugInDriverRef driver,
                                                      AudioObjectID id, UInt64 action, void *info)
{
    (void)driver;
    (void)id;
    (void)action;
    (void)info;
    return kAudioHardwareUnsupportedOperationError;
}

typedef struct {
    void *data;
    UInt32 capacity;
    UInt32 size;
    const void *qualifier;
    UInt32 qualifierSize;
} Property;

static OSStatus PropertyValue(Property *out, const void *value, UInt32 size)
{
    if (out->data && out->capacity < size)
        return kAudioHardwareBadPropertySizeError;

    out->size = size;
    if (out->data && size)
        memcpy(out->data, value, size);
    return noErr;
}

static OSStatus PropertyU32(Property *out, UInt32 value)
{
    return PropertyValue(out, &value, sizeof(value));
}

static OSStatus PropertyString(Property *out, CFStringRef value)
{
    OSStatus result = PropertyValue(out, &value, sizeof(value));
    if (result == noErr && out->data)
        CFRetain(value);
    return result;
}

static OSStatus PropertyIDs(Property *out, const AudioObjectID *ids, UInt32 count)
{
    if (out->data && count > out->capacity / sizeof(*ids))
        count = out->capacity / sizeof(*ids);
    return PropertyValue(out, ids, count * sizeof(*ids));
}

static OSStatus TranslateUID(Property *out)
{
    if (!out->data)
        return PropertyU32(out, kAudioObjectUnknown);
    if (out->qualifierSize != sizeof(CFStringRef) || !out->qualifier)
        return kAudioHardwareBadPropertySizeError;

    CFStringRef uid;
    memcpy(&uid, out->qualifier, sizeof(uid));
    if (!uid || CFGetTypeID(uid) != CFStringGetTypeID())
        return kAudioHardwareIllegalOperationError;

    AudioObjectID id = kAudioObjectUnknown;
    if (CFEqual(uid, DeviceUID(&gMicrophone)))
        id = kMicrophone;
    else if (CFEqual(uid, DeviceUID(&gFeeder)))
        id = kFeeder;
    return PropertyU32(out, id);
}

static OSStatus PluginProperty(AudioObjectPropertySelector selector, Property *out)
{
    static const AudioObjectID devices[] = { kMicrophone, kFeeder };
    switch (selector) {
        case kAudioObjectPropertyClass:
            return PropertyU32(out, kAudioPlugInClassID);
        case kAudioObjectPropertyOwner:
            return PropertyU32(out, kAudioObjectUnknown);
        case kAudioObjectPropertyName:
            return PropertyString(out, CFSTR("RadioMic"));
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
            return PropertyIDs(out, devices, sizeof(devices) / sizeof(devices[0]));
        case kAudioPlugInPropertyBundleID:
            return PropertyString(out, CFSTR("local.radiomic.driver"));
        case kAudioPlugInPropertyBoxList:
        case kAudioPlugInPropertyClockDeviceList:
            return PropertyIDs(out, NULL, 0);
        case kAudioPlugInPropertyTranslateUIDToDevice:
            return TranslateUID(out);
        case kAudioPlugInPropertyResourceBundle:
            return PropertyString(out, CFSTR(""));
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus DeviceProperty(const Device *device, const AudioObjectPropertyAddress *address,
                               Property *out)
{
    AudioObjectPropertyScope direction = device->input
        ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput;
    bool global = address->mScope == kAudioObjectPropertyScopeGlobal;
    bool hasStream = global || address->mScope == direction;

    switch (address->mSelector) {
        case kAudioObjectPropertyClass:
            return PropertyU32(out, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner:
            return PropertyU32(out, kAudioObjectPlugInObject);
        case kAudioObjectPropertyName:
            return PropertyString(out, device->input ? CFSTR("RadioMic Microphone") : CFSTR("RadioMic Feeder"));
        case kAudioDevicePropertyDeviceUID:
            return PropertyString(out, DeviceUID(device));
        case kAudioDevicePropertyModelUID:
            return PropertyString(out, device->input
                ? CFSTR("local.radiomic.microphone.model") : CFSTR("local.radiomic.feeder.model"));
        case kAudioDevicePropertyTransportType:
            return PropertyU32(out, kAudioDeviceTransportTypeVirtual);
        case kAudioDevicePropertyRelatedDevices:
            return PropertyIDs(out, &device->id, 1);
        case kAudioDevicePropertyClockDomain:
            return PropertyU32(out, 'rMic');
        case kAudioDevicePropertyDeviceIsAlive:
            return PropertyU32(out, 1);
        case kAudioDevicePropertyDeviceIsRunning:
            return PropertyU32(out, atomic_load(&device->running));
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
            return PropertyU32(out, device->input && hasStream);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
            return PropertyU32(out, 0);
        case kAudioDevicePropertyLatency:
            return PropertyU32(out, device->input && hasStream ? kRadioMicInputLatency : 0);
        case kAudioDevicePropertySafetyOffset:
            return PropertyU32(out, 0);
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyStreams:
            return PropertyIDs(out, &device->stream, hasStream ? 1 : 0);
        case kAudioObjectPropertyControlList:
            return PropertyIDs(out, NULL, 0);
        case kAudioDevicePropertyStreamConfiguration: {
            AudioBufferList list = {
                .mNumberBuffers = hasStream ? 1 : 0,
                .mBuffers = {{ .mNumberChannels = kRadioMicChannels }}
            };
            UInt32 size = hasStream ? sizeof(list) : offsetof(AudioBufferList, mBuffers);
            return PropertyValue(out, &list, size);
        }
        case kAudioDevicePropertyNominalSampleRate:
            return PropertyValue(out, &kFormat.mSampleRate, sizeof(kFormat.mSampleRate));
        case kAudioDevicePropertyAvailableNominalSampleRates: {
            static const AudioValueRange rate = { kRadioMicRate, kRadioMicRate };
            return PropertyValue(out, &rate, sizeof(rate));
        }
        case kAudioDevicePropertyIsHidden:
            return PropertyU32(out, !device->input);
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            static const UInt32 stereo[] = { 1, 2 };
            if (hasStream)
                return PropertyValue(out, stereo, sizeof(stereo));
            break;
        }
        case kAudioDevicePropertyPreferredChannelLayout: {
            static const AudioChannelLayout layout = { .mChannelLayoutTag = kAudioChannelLayoutTag_Stereo };
            if (hasStream)
                return PropertyValue(out, &layout, offsetof(AudioChannelLayout, mChannelDescriptions));
            break;
        }
        case kAudioDevicePropertyZeroTimeStampPeriod:
            return PropertyU32(out, kRadioMicClockPeriod);
        case kAudioDevicePropertyClockAlgorithm:
            return PropertyU32(out, kAudioDeviceClockAlgorithmRaw);
        case kAudioDevicePropertyClockIsStable:
            return PropertyU32(out, 1);
        default:
            break;
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus StreamProperty(const Device *device, AudioObjectPropertySelector selector,
                               Property *out)
{
    switch (selector) {
        case kAudioObjectPropertyClass:
            return PropertyU32(out, kAudioStreamClassID);
        case kAudioObjectPropertyOwner:
            return PropertyU32(out, device->id);
        case kAudioObjectPropertyOwnedObjects:
            return PropertyIDs(out, NULL, 0);
        case kAudioStreamPropertyIsActive:
            return PropertyU32(out, 1);
        case kAudioStreamPropertyDirection:
            return PropertyU32(out, device->input);
        case kAudioStreamPropertyTerminalType:
            return PropertyU32(out, device->input ? kAudioStreamTerminalTypeMicrophone : kAudioStreamTerminalTypeLine);
        case kAudioStreamPropertyStartingChannel:
            return PropertyU32(out, 1);
        case kAudioStreamPropertyLatency:
            return PropertyU32(out, 0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            return PropertyValue(out, &kFormat, sizeof(kFormat));
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            AudioStreamRangedDescription range = {
                .mFormat = kFormat,
                .mSampleRateRange = { kRadioMicRate, kRadioMicRate }
            };
            return PropertyValue(out, &range, sizeof(range));
        }
        default:
            return kAudioHardwareUnknownPropertyError;
    }
}

static OSStatus ReadProperty(AudioServerPlugInDriverRef driver, AudioObjectID id,
                             const AudioObjectPropertyAddress *address, Property *out)
{
    Device *device = GetDevice(id);
    Device *stream = GetStreamDevice(id);
    bool plugin = id == kAudioObjectPlugInObject;
    if (driver != &gDriver || (!plugin && !device && !stream))
        return kAudioHardwareBadObjectError;

    AudioObjectPropertyScope scope = address->mScope;
    bool global = scope == kAudioObjectPropertyScopeGlobal;
    if (address->mElement != kAudioObjectPropertyElementMain ||
        (!global && (!device || (scope != kAudioObjectPropertyScopeInput &&
                                  scope != kAudioObjectPropertyScopeOutput))))
        return kAudioHardwareUnknownPropertyError;

    switch (address->mSelector) {
        case kAudioObjectPropertyBaseClass:
            return PropertyU32(out, kAudioObjectClassID);
        case kAudioObjectPropertyManufacturer:
            return PropertyString(out, CFSTR("RadioMic"));
        default:
            break;
    }

    if (plugin)
        return PluginProperty(address->mSelector, out);
    if (device)
        return DeviceProperty(device, address, out);
    return StreamProperty(stream, address->mSelector, out);
}

static Boolean STDMETHODCALLTYPE HasProperty(AudioServerPlugInDriverRef driver, AudioObjectID id,
                                             pid_t process, const AudioObjectPropertyAddress *address)
{
    (void)process;
    Property property = {0};
    return ReadProperty(driver, id, address, &property) == noErr;
}

static OSStatus STDMETHODCALLTYPE IsPropertySettable(AudioServerPlugInDriverRef driver,
                                                       AudioObjectID id, pid_t process,
                                                       const AudioObjectPropertyAddress *address,
                                                       Boolean *settable)
{
    (void)process;
    Property property = {0};
    OSStatus result = ReadProperty(driver, id, address, &property);
    if (result == noErr) {
        *settable = address->mSelector == kAudioDevicePropertyNominalSampleRate ||
                    address->mSelector == kAudioStreamPropertyVirtualFormat ||
                    address->mSelector == kAudioStreamPropertyPhysicalFormat;
    }
    return result;
}

static OSStatus STDMETHODCALLTYPE GetPropertyDataSize(AudioServerPlugInDriverRef driver,
                                                       AudioObjectID id, pid_t process,
                                                       const AudioObjectPropertyAddress *address,
                                                       UInt32 qualifierSize, const void *qualifier,
                                                       UInt32 *size)
{
    (void)process;
    Property property = { .qualifier = qualifier, .qualifierSize = qualifierSize };
    OSStatus result = ReadProperty(driver, id, address, &property);
    *size = property.size;
    return result;
}

static OSStatus STDMETHODCALLTYPE GetPropertyData(AudioServerPlugInDriverRef driver,
                                                   AudioObjectID id, pid_t process,
                                                   const AudioObjectPropertyAddress *address,
                                                   UInt32 qualifierSize, const void *qualifier,
                                                   UInt32 capacity, UInt32 *size, void *data)
{
    (void)process;
    Property property = {
        .data = data,
        .capacity = capacity,
        .qualifier = qualifier,
        .qualifierSize = qualifierSize
    };
    OSStatus result = ReadProperty(driver, id, address, &property);
    *size = property.size;
    return result;
}

static OSStatus STDMETHODCALLTYPE SetPropertyData(AudioServerPlugInDriverRef driver,
                                                   AudioObjectID id, pid_t process,
                                                   const AudioObjectPropertyAddress *address,
                                                   UInt32 qualifierSize, const void *qualifier,
                                                   UInt32 size, const void *data)
{
    (void)qualifierSize;
    (void)qualifier;
    Boolean settable;
    OSStatus result = IsPropertySettable(driver, id, process, address, &settable);
    if (result != noErr)
        return result;
    if (!settable)
        return kAudioHardwareIllegalOperationError;

    // An aggregate may request the existing fixed format while configuring its members.
    if (address->mSelector == kAudioDevicePropertyNominalSampleRate) {
        Float64 rate;
        if (size != sizeof(rate))
            return kAudioHardwareBadPropertySizeError;
        memcpy(&rate, data, sizeof(rate));
        return rate == kRadioMicRate ? noErr : kAudioDeviceUnsupportedFormatError;
    }

    AudioStreamBasicDescription format;
    if (size != sizeof(format))
        return kAudioHardwareBadPropertySizeError;
    memcpy(&format, data, sizeof(format));
    bool matches = format.mSampleRate == kFormat.mSampleRate &&
                   format.mFormatID == kFormat.mFormatID &&
                   format.mFormatFlags == kFormat.mFormatFlags &&
                   format.mBytesPerPacket == kFormat.mBytesPerPacket &&
                   format.mFramesPerPacket == kFormat.mFramesPerPacket &&
                   format.mBytesPerFrame == kFormat.mBytesPerFrame &&
                   format.mChannelsPerFrame == kFormat.mChannelsPerFrame &&
                   format.mBitsPerChannel == kFormat.mBitsPerChannel;
    return matches ? noErr : kAudioDeviceUnsupportedFormatError;
}

static OSStatus STDMETHODCALLTYPE GetZeroTimeStamp(AudioServerPlugInDriverRef driver,
                                                    AudioObjectID id, UInt32 client,
                                                    Float64 *sample, UInt64 *host, UInt64 *seed)
{
    (void)client;
    if (driver != &gDriver || !GetDevice(id))
        return kAudioHardwareBadObjectError;
    TransportZeroTimeStamp(sample, host, seed);
    return noErr;
}

static Boolean SupportsOperation(AudioObjectID id, UInt32 operation)
{
    return (id == kMicrophone && operation == kAudioServerPlugInIOOperationReadInput) ||
           (id == kFeeder && operation == kAudioServerPlugInIOOperationWriteMix);
}

static OSStatus STDMETHODCALLTYPE WillDoIOOperation(AudioServerPlugInDriverRef driver,
                                                    AudioObjectID id, UInt32 client,
                                                    UInt32 operation, Boolean *willDo, Boolean *inPlace)
{
    (void)client;
    if (driver != &gDriver || !GetDevice(id))
        return kAudioHardwareBadObjectError;
    *willDo = SupportsOperation(id, operation);
    *inPlace = true;
    return noErr;
}

static OSStatus STDMETHODCALLTYPE IOOperationBoundary(AudioServerPlugInDriverRef driver,
                                                       AudioObjectID id, UInt32 client,
                                                       UInt32 operation, UInt32 frames,
                                                       const AudioServerPlugInIOCycleInfo *cycle)
{
    (void)client;
    (void)operation;
    (void)frames;
    (void)cycle;
    return driver == &gDriver && GetDevice(id) ? noErr : kAudioHardwareBadObjectError;
}

static OSStatus STDMETHODCALLTYPE DoIOOperation(AudioServerPlugInDriverRef driver, AudioObjectID id,
                                                 AudioObjectID stream, UInt32 client,
                                                 UInt32 operation, UInt32 frames,
                                                 const AudioServerPlugInIOCycleInfo *cycle,
                                                 void *buffer, void *secondary)
{
    (void)client;
    (void)secondary;
    Device *device = GetDevice(id);
    if (driver != &gDriver || !device)
        return kAudioHardwareBadObjectError;
    if (stream != device->stream)
        return kAudioHardwareBadStreamError;
    if (!SupportsOperation(id, operation) || frames == 0)
        return noErr;
    if (!buffer || !cycle)
        return kAudioHardwareIllegalOperationError;

    if (device->input)
        TransportRead(&cycle->mInputTime, frames, buffer);
    else
        TransportWrite(&cycle->mOutputTime, frames, buffer);
    return noErr;
}

static AudioServerPlugInDriverInterface gInterface = {
    .QueryInterface = QueryInterface,
    .AddRef = AddRef,
    .Release = Release,
    .Initialize = Initialize,
    .CreateDevice = CreateDevice,
    .DestroyDevice = DestroyDevice,
    .AddDeviceClient = AddDeviceClient,
    .RemoveDeviceClient = RemoveDeviceClient,
    .PerformDeviceConfigurationChange = ConfigurationChange,
    .AbortDeviceConfigurationChange = ConfigurationChange,
    .HasProperty = HasProperty,
    .IsPropertySettable = IsPropertySettable,
    .GetPropertyDataSize = GetPropertyDataSize,
    .GetPropertyData = GetPropertyData,
    .SetPropertyData = SetPropertyData,
    .StartIO = StartIO,
    .StopIO = StopIO,
    .GetZeroTimeStamp = GetZeroTimeStamp,
    .WillDoIOOperation = WillDoIOOperation,
    .BeginIOOperation = IOOperationBoundary,
    .DoIOOperation = DoIOOperation,
    .EndIOOperation = IOOperationBoundary
};

static AudioServerPlugInDriverInterface *gDriver = &gInterface;

__attribute__((visibility("default")))
void *RadioMic_Create(CFAllocatorRef allocator, CFUUIDRef type)
{
    (void)allocator;
    if (!type || !CFEqual(type, kAudioServerPlugInTypeUUID))
        return NULL;

    AddRef(&gDriver);
    return &gDriver;
}
