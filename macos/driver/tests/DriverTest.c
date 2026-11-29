#include <CoreAudio/AudioServerPlugIn.h>

#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static AudioServerPlugInDriverRef gDriver;
static AudioObjectID gInput, gOutput, gInputStream, gOutputStream;
static UInt32 gLatency;

static OSStatus Read(AudioObjectID object, AudioObjectPropertySelector selector,
                     AudioObjectPropertyScope scope, UInt32 *size, void *out)
{
    AudioObjectPropertyAddress address = { selector, scope, kAudioObjectPropertyElementMain };
    return (*gDriver)->GetPropertyData(gDriver, object, 0, &address, 0, NULL, *size, size, out);
}

static UInt32 Scalar(AudioObjectID object, AudioObjectPropertySelector selector,
                     AudioObjectPropertyScope scope)
{
    UInt32 value = 0;
    UInt32 size = sizeof(value);
    assert(Read(object, selector, scope, &size, &value) == noErr && size == sizeof(value));
    return value;
}

static AudioObjectID Device(CFStringRef uid)
{
    AudioObjectPropertyAddress address = {
        kAudioPlugInPropertyTranslateUIDToDevice, kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    assert((*gDriver)->GetPropertyData(gDriver, kAudioObjectPlugInObject, 0, &address,
                                       sizeof(uid), &uid, size, &size, &device) == noErr);
    return device;
}

static void TestProperties(void)
{
    const AudioObjectPropertyScope global = kAudioObjectPropertyScopeGlobal;
    const AudioObjectPropertyScope input = kAudioObjectPropertyScopeInput;
    const AudioObjectPropertyScope output = kAudioObjectPropertyScopeOutput;

    gInput = Device(CFSTR("local.radiomic.microphone"));
    gOutput = Device(CFSTR("local.radiomic.feeder"));
    assert(gInput != gOutput && gInput != kAudioObjectUnknown && gOutput != kAudioObjectUnknown);
    assert(Device(CFSTR("local.radiomic.invalid")) == kAudioObjectUnknown);
    AudioObjectID devices[2];
    UInt32 size = sizeof(devices);
    assert(Read(kAudioObjectPlugInObject, kAudioPlugInPropertyDeviceList, global, &size, devices) == noErr);
    assert(size == sizeof(devices) && devices[0] == gInput && devices[1] == gOutput);
    size = sizeof(devices[0]);
    assert(Read(kAudioObjectPlugInObject, kAudioPlugInPropertyDeviceList, global, &size, devices) == noErr);
    assert(size == sizeof(devices[0]) && devices[0] == gInput);

    CFStringRef name;
    size = sizeof(name);
    assert(Read(gInput, kAudioObjectPropertyName, global, &size, &name) == noErr);
    assert(CFEqual(name, CFSTR("RadioMic Microphone")));
    CFRelease(name);
    assert(Scalar(gInput, kAudioDevicePropertyIsHidden, global) == 0);
    assert(Scalar(gOutput, kAudioDevicePropertyIsHidden, global) == 1);
    assert(Scalar(gInput, kAudioDevicePropertyDeviceCanBeDefaultDevice, input) == 1);
    assert(Scalar(gInput, kAudioDevicePropertyDeviceCanBeDefaultDevice, output) == 0);
    assert(Scalar(gOutput, kAudioDevicePropertyDeviceCanBeDefaultDevice, output) == 0);
    assert(Scalar(gInput, kAudioDevicePropertyClockDomain, global) ==
           Scalar(gOutput, kAudioDevicePropertyClockDomain, global));
    gLatency = Scalar(gInput, kAudioDevicePropertyLatency, input);
    assert(gLatency > 0);
    size = sizeof(gInputStream);
    assert(Read(gInput, kAudioDevicePropertyStreams, input, &size, &gInputStream) == noErr);
    assert(size == sizeof(gInputStream));
    size = sizeof(gOutputStream);
    assert(Read(gOutput, kAudioDevicePropertyStreams, output, &size, &gOutputStream) == noErr);
    assert(size == sizeof(gOutputStream));
    AudioObjectID unwanted = UINT32_MAX;
    size = sizeof(unwanted);
    assert(Read(gInput, kAudioDevicePropertyStreams, output, &size, &unwanted) == noErr);
    assert(size == 0 && unwanted == UINT32_MAX);
    size = sizeof(unwanted);
    assert(Read(gOutput, kAudioDevicePropertyStreams, input, &size, &unwanted) == noErr);
    assert(size == 0 && unwanted == UINT32_MAX);

    const AudioObjectID streams[] = { gInputStream, gOutputStream };
    for (size_t i = 0; i < sizeof(streams) / sizeof(streams[0]); ++i) {
        AudioObjectID stream = streams[i];
        assert(Scalar(stream, kAudioStreamPropertyDirection, global) == (i == 0));
        AudioStreamBasicDescription format;
        size = sizeof(format);
        assert(Read(stream, kAudioStreamPropertyVirtualFormat, global, &size, &format) == noErr);
        assert(size == sizeof(format) && format.mSampleRate == 48000 &&
               format.mFormatID == kAudioFormatLinearPCM &&
               format.mFormatFlags == kAudioFormatFlagsNativeFloatPacked &&
               format.mBitsPerChannel == 32 && format.mChannelsPerFrame == 2 &&
               format.mBytesPerFrame == 2 * sizeof(Float32));
        AudioObjectPropertyAddress address = {
            kAudioStreamPropertyVirtualFormat, global, kAudioObjectPropertyElementMain
        };
        assert((*gDriver)->SetPropertyData(gDriver, stream, 0, &address,
                                           0, NULL, size, &format) == noErr);
        format.mChannelsPerFrame = 1;
        assert((*gDriver)->SetPropertyData(gDriver, stream, 0, &address, 0, NULL, size, &format) ==
               kAudioDeviceUnsupportedFormatError);
    }
    UInt32 shortValue = UINT32_MAX;
    size = 1;
    assert(Read(gInput, kAudioDevicePropertyLatency, input, &size, &shortValue) ==
           kAudioHardwareBadPropertySizeError);
    assert(shortValue == UINT32_MAX);
    AudioObjectPropertyAddress unknown = { 'xxxx', global, kAudioObjectPropertyElementMain };
    assert(!(*gDriver)->HasProperty(gDriver, gInput, 0, &unknown));
}

static void IO(bool input, UInt32 client, AudioTimeStamp time, UInt32 frames, Float32 *samples)
{
    AudioServerPlugInIOCycleInfo cycle = {0};
    cycle.mInputTime = time;
    cycle.mOutputTime = time;

    AudioObjectID device = input ? gInput : gOutput;
    AudioObjectID stream = input ? gInputStream : gOutputStream;
    UInt32 operation = input ? kAudioServerPlugInIOOperationReadInput
                             : kAudioServerPlugInIOOperationWriteMix;
    assert((*gDriver)->DoIOOperation(gDriver, device, stream, client, operation,
                                     frames, &cycle, samples, NULL) == noErr);
}

static void Write(Float64 sample, UInt32 count, Float32 *samples)
{
    AudioTimeStamp time = { .mSampleTime = sample, .mFlags = kAudioTimeStampSampleTimeValid };
    IO(false, 3, time, count, samples);
}

static void ReadInput(Float64 sample, UInt32 client, UInt32 count, Float32 *samples)
{
    AudioTimeStamp time = { .mSampleTime = sample + gLatency, .mFlags = kAudioTimeStampSampleTimeValid };
    IO(true, client, time, count, samples);
}

static void TestTransport(void)
{
    Boolean willDo, inPlace;
    assert((*gDriver)->WillDoIOOperation(gDriver, gInput, 1, kAudioServerPlugInIOOperationReadInput,
                                         &willDo, &inPlace) == noErr && willDo && inPlace);
    assert((*gDriver)->WillDoIOOperation(gDriver, gInput, 1, kAudioServerPlugInIOOperationWriteMix,
                                         &willDo, &inPlace) == noErr && !willDo);
    assert((*gDriver)->WillDoIOOperation(gDriver, gOutput, 3, kAudioServerPlugInIOOperationWriteMix,
                                         &willDo, &inPlace) == noErr && willDo && inPlace);
    assert((*gDriver)->WillDoIOOperation(gDriver, gOutput, 3, kAudioServerPlugInIOOperationReadInput,
                                         &willDo, &inPlace) == noErr && !willDo);

    assert((*gDriver)->StartIO(gDriver, gInput, 1) == noErr);
    assert((*gDriver)->StartIO(gDriver, gInput, 2) == noErr);

    Float64 sample, otherSample;
    UInt64 host, seed, otherHost, otherSeed;
    assert((*gDriver)->GetZeroTimeStamp(gDriver, gInput, 1, &sample, &host, &seed) == noErr);
    assert((*gDriver)->GetZeroTimeStamp(gDriver, gOutput, 3, &otherSample, &otherHost, &otherSeed) == noErr);
    assert(sample == otherSample && host == otherHost && seed == otherSeed && host != 0);

    Float32 signal[] = {0.125f, -0.125f, 0.25f, -0.25f, 0.5f, -0.5f};
    Float32 result[8];
    Float32 zeros[8] = {0};
    for (size_t i = 0; i < sizeof(result) / sizeof(result[0]); ++i)
        result[i] = 1;
    Write(100, 3, signal); // Feeder still closed.
    ReadInput(100, 1, 4, result);
    assert(memcmp(result, zeros, sizeof(result)) == 0);

    assert((*gDriver)->StartIO(gDriver, gOutput, 3) == noErr);
    Write(100, 3, signal);
    for (UInt32 client = 1; client <= 2; ++client) {
        ReadInput(99, client, 4, result);
        assert(result[0] == 0 && result[1] == 0);
        assert(memcmp(result + 2, signal, sizeof(signal)) == 0);
    }
    ReadInput(102, 1, 4, result);
    assert(result[0] == 0.5f && result[1] == -0.5f);
    assert(memcmp(result + 2, zeros, 6 * sizeof(Float32)) == 0);

    // Real-time host timestamps work when a callback lacks sample time.
    AudioTimeStamp hostOnly = { .mHostTime = host, .mFlags = kAudioTimeStampHostTimeValid };
    IO(false, 3, hostOnly, 3, signal);
    ReadInput(sample, 2, 3, result);
    assert(memcmp(result, signal, sizeof(signal)) == 0);

    // Wrap the storage without exposing overwritten frames at the old timestamp.
    enum { beyondRing = 1 << 20 };
    Write(100 + beyondRing, 3, signal);
    ReadInput(100, 1, 3, result);
    assert(memcmp(result, zeros, sizeof(signal)) == 0);
    ReadInput(100 + beyondRing, 2, 3, result);
    assert(memcmp(result, signal, sizeof(signal)) == 0);
    assert((*gDriver)->StopIO(gDriver, gOutput, 3) == noErr);
    ReadInput(100 + beyondRing, 1, 3, result);
    assert(memcmp(result, zeros, sizeof(signal)) == 0);

    assert((*gDriver)->StartIO(gDriver, gOutput, 3) == noErr);
    ReadInput(100 + beyondRing, 2, 3, result);
    assert(memcmp(result, zeros, sizeof(signal)) == 0);
    Write(100 + beyondRing, 3, signal);
    ReadInput(100 + beyondRing, 2, 3, result);
    assert(memcmp(result, signal, sizeof(signal)) == 0);

    AudioServerPlugInClientInfo lostClient = { .mClientID = 3 };
    assert((*gDriver)->RemoveDeviceClient(gDriver, gOutput, &lostClient) == noErr);
    ReadInput(100 + beyondRing, 1, 3, result);
    assert(memcmp(result, zeros, sizeof(signal)) == 0);

    const AudioObjectPropertyScope global = kAudioObjectPropertyScopeGlobal;
    assert(Scalar(gOutput, kAudioDevicePropertyDeviceIsRunning, global) == 0);
    assert((*gDriver)->StopIO(gDriver, gInput, 1) == noErr);
    assert(Scalar(gInput, kAudioDevicePropertyDeviceIsRunning, global) == 1);
    assert((*gDriver)->StopIO(gDriver, gInput, 2) == noErr);
    assert(Scalar(gInput, kAudioDevicePropertyDeviceIsRunning, global) == 0);
}

enum { kStressFrames = 256, kStressIterations = 6000 };

static void *WriteStress(void *unused)
{
    (void)unused;
    Float32 signal[kStressFrames * 2];
    for (unsigned i = 0; i < kStressIterations; ++i) {
        for (unsigned j = 0; j < kStressFrames; ++j) {
            signal[j * 2] = i % 2 ? 0.125f : 0.25f;
            signal[j * 2 + 1] = -signal[j * 2];
        }
        Write(i * kStressFrames, kStressFrames, signal);
    }
    return NULL;
}

static void *ReadStress(void *index)
{
    UInt32 client = (UInt32)(uintptr_t)index;
    Float32 result[kStressFrames * 2];
    for (unsigned i = 0; i < kStressIterations; ++i) {
        ReadInput(i * kStressFrames, client, kStressFrames, result);
        Float32 expected = i % 2 ? 0.125f : 0.25f;
        for (unsigned j = 0; j < kStressFrames; ++j) {
            Float32 left = result[j * 2], right = result[j * 2 + 1];
            assert((left == 0 || left == expected) && right == -left);
        }
    }
    return NULL;
}

static void TestConcurrentIO(void)
{
    assert((*gDriver)->StartIO(gDriver, gInput, 1) == noErr);
    assert((*gDriver)->StartIO(gDriver, gInput, 2) == noErr);
    assert((*gDriver)->StartIO(gDriver, gOutput, 3) == noErr);
    pthread_t writer, first, second;
    assert(pthread_create(&writer, NULL, WriteStress, NULL) == 0);
    assert(pthread_create(&first, NULL, ReadStress, (void *)(uintptr_t)1) == 0);
    assert(pthread_create(&second, NULL, ReadStress, (void *)(uintptr_t)2) == 0);
    assert(pthread_join(writer, NULL) == 0);
    assert(pthread_join(first, NULL) == 0);
    assert(pthread_join(second, NULL) == 0);
    assert((*gDriver)->StopIO(gDriver, gOutput, 3) == noErr);
    assert((*gDriver)->StopIO(gDriver, gInput, 1) == noErr);
    assert((*gDriver)->StopIO(gDriver, gInput, 2) == noErr);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)argv[1],
                                                          strlen(argv[1]), true);
    assert(url);
    CFPlugInRef plugin = CFPlugInCreate(NULL, url);
    CFRelease(url);
    assert(plugin);
    CFBundleRef bundle = CFPlugInGetBundle(plugin);
    assert(CFEqual(CFBundleGetIdentifier(bundle), CFSTR("local.radiomic.driver")));

    CFArrayRef factories = CFPlugInFindFactoriesForPlugInTypeInPlugIn(kAudioServerPlugInTypeUUID, plugin);
    assert(factories && CFArrayGetCount(factories) == 1);
    gDriver = CFPlugInInstanceCreate(NULL, CFArrayGetValueAtIndex(factories, 0),
                                    kAudioServerPlugInTypeUUID);
    assert(gDriver && *gDriver);
    CFRelease(factories);

    void *interface = NULL;
    assert((*gDriver)->QueryInterface(gDriver, CFUUIDGetUUIDBytes(kAudioServerPlugInDriverInterfaceUUID),
                                      &interface) == S_OK && interface == gDriver);
    assert((*gDriver)->Release(gDriver) == 1);
    AudioServerPlugInHostInterface host = {0};
    assert((*gDriver)->Initialize(gDriver, &host) == noErr);
    TestProperties();
    TestTransport();
    TestConcurrentIO();
    assert((*gDriver)->Release(gDriver) == 0);
    CFRelease(plugin);
    puts("RadioMic.driver passed factory, device properties, loopback, lifecycle and concurrent IO tests");
    return 0;
}
