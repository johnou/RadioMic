#include "RadioIO.h"
#include <CoreAudio/AudioServerPlugIn.h>

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { Rate = 48000, FixtureFrames = 96000, MaxBlock = 1024, FeederClient = 3 };

typedef struct {
    AudioObjectID device;
    AudioObjectID stream;
} Endpoint;

static AudioServerPlugInDriverRef driver;
static Endpoint microphone;
static Endpoint feeder;
static UInt32 latency;
static unsigned maximumError;
static size_t comparedFrames;
static Float64 nextInputSample;

static void Property(AudioObjectID object, AudioObjectPropertySelector selector,
                     AudioObjectPropertyScope scope, UInt32 qualifierBytes, const void *qualifier,
                     void *value)
{
    AudioObjectPropertyAddress address = { selector, scope, kAudioObjectPropertyElementMain };
    UInt32 size = sizeof(UInt32);
    assert((*driver)->GetPropertyData(driver, object, 0, &address, qualifierBytes, qualifier,
                                      size, &size, value) == noErr);
    assert(size == sizeof(UInt32));
}

static Endpoint FindEndpoint(CFStringRef uid, AudioObjectPropertyScope scope)
{
    Endpoint endpoint = {0};
    Property(kAudioObjectPlugInObject, kAudioPlugInPropertyTranslateUIDToDevice,
             kAudioObjectPropertyScopeGlobal, sizeof(uid), &uid, &endpoint.device);
    assert(endpoint.device != kAudioObjectUnknown);
    Property(endpoint.device, kAudioDevicePropertyStreams, scope, 0, NULL, &endpoint.stream);
    assert(endpoint.stream != kAudioObjectUnknown);
    return endpoint;
}

// Match the synthetic input used to generate Tests/PortableDSP/1.0.2.pcm.
static float InputSample(unsigned fixture, size_t frame)
{
    size_t ms = frame / 48;
    bool active = ms >= 30 && ms < 230;
    if (fixture == 2 && ms >= 430 && ms < 650) active = true;
    if (fixture == 3 && ms >= 950 && ms < 1180) active = true;
    if (!active || fixture == 4) return 0;
    int fundamental = abs((int)(frame % 274) - 137) - 68;
    int harmonic = abs((int)(frame % 61) - 30) - 15;
    float gain = fixture == 0 ? 0.018f : fixture == 1 ? 0.85f : 0.22f;
    return (fundamental + harmonic) * gain * ((ms / 37) % 2 ? 1.0f : 0.55f) / 84.0f;
}

static AudioTimeStamp TimeAt(Float64 sample)
{
    return (AudioTimeStamp){ .mSampleTime = sample, .mFlags = kAudioTimeStampSampleTimeValid };
}

static void Feed(RadioIO *io, Float64 outputSampleTime, unsigned fixture, size_t first, UInt32 frames)
{
    Float32 physical[MaxBlock], output[MaxBlock * 2] = {0};
    for (size_t i = 0; i < frames; ++i)
        physical[i] = InputSample(fixture, first + i);

    AudioBufferList input = { 1, { { 1, frames * sizeof(Float32), physical } } };
    AudioBufferList rendered = { 1, { { 2, frames * 2 * sizeof(Float32), output } } };
    AudioTimeStamp inputTime = TimeAt(nextInputSample);
    AudioTimeStamp outputTime = TimeAt(outputSampleTime);
    assert(RadioIOCallback(0, &inputTime, &input, &inputTime, &rendered, &outputTime, io) == noErr);
    nextInputSample += frames;

    AudioServerPlugInIOCycleInfo cycle = { .mOutputTime = outputTime };
    assert((*driver)->DoIOOperation(driver, feeder.device, feeder.stream, FeederClient,
                                     kAudioServerPlugInIOOperationWriteMix, frames, &cycle,
                                     output, NULL) == noErr);
}

static void Capture(Float64 sample, UInt32 client, UInt32 frames, Float32 *output)
{
    AudioServerPlugInIOCycleInfo cycle = { .mInputTime = TimeAt(sample + latency) };
    assert((*driver)->DoIOOperation(driver, microphone.device, microphone.stream, client,
                                     kAudioServerPlugInIOOperationReadInput, frames, &cycle,
                                     output, NULL) == noErr);
}

static void CheckFixture(RadioIO *io, FILE *reference, Float64 start, unsigned fixture, size_t frames)
{
    const UInt32 sizes[] = { 127, 480, 13, 1024, 1 };
    Float32 first[MaxBlock * 2], second[MaxBlock * 2];
    assert(fseek(reference, (long)fixture * FixtureFrames * 2, SEEK_SET) == 0);
    for (size_t offset = 0, block = 0; offset < frames; ++block) {
        UInt32 count = sizes[block % (sizeof(sizes) / sizeof(sizes[0]))];
        if (count > frames - offset) count = (UInt32)(frames - offset);
        Feed(io, start + offset, fixture, offset, count);
        Capture(start + offset, 1, count, first);

        // The second client consumes the same interval with different buffer boundaries.
        UInt32 split = count / 2;
        if (split) Capture(start + offset, 2, split, second);
        Capture(start + offset + split, 2, count - split, second + 2 * split);
        assert(memcmp(first, second, count * 2 * sizeof(Float32)) == 0);

        for (size_t i = 0; i < count; ++i) {
            int lo = fgetc(reference), hi = fgetc(reference);
            assert(lo != EOF && hi != EOF);
            int expected = (hi < 128 ? hi : hi - 256) * 256 + lo;
            Float32 sample = first[i * 2];
            assert(isfinite(sample) && fabsf(sample) < 1 && sample == first[i * 2 + 1]);
            int observed = (int)lroundf(sample * 32767.0f);
            unsigned error = (unsigned)abs(observed - expected);
            if (error > 2) {
                fprintf(stderr, "Fixture %u frame %zu: got %d, expected %d\n",
                        fixture, offset + i, observed, expected);
                abort();
            }
            if (error > maximumError) maximumError = error;
        }
        comparedFrames += count;
        offset += count;
    }
}

static void SetRunning(RadioIO *io, bool running)
{
    RadioIOSetPaused(io, !running);
    OSStatus result = running ? (*driver)->StartIO(driver, feeder.device, FeederClient) :
                                (*driver)->StopIO(driver, feeder.device, FeederClient);
    assert(result == noErr);
}

static void CheckSilence(Float64 sample)
{
    const Float32 zeros[128] = {0};
    Float32 received[128];
    for (UInt32 client = 1; client <= 2; ++client) {
        memset(received, 0xff, sizeof(received));
        Capture(sample, client, 64, received);
        assert(memcmp(received, zeros, sizeof(received)) == 0);
    }
}

int main(int argc, char **argv)
{
    assert(argc == 3);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)argv[1],
                                                          strlen(argv[1]), true);
    assert(url);
    CFPlugInRef plugin = CFPlugInCreate(NULL, url);
    CFRelease(url);
    assert(plugin);
    CFArrayRef factories = CFPlugInFindFactoriesForPlugInTypeInPlugIn(kAudioServerPlugInTypeUUID, plugin);
    assert(factories && CFArrayGetCount(factories) == 1);
    driver = CFPlugInInstanceCreate(NULL, CFArrayGetValueAtIndex(factories, 0),
                                   kAudioServerPlugInTypeUUID);
    CFRelease(factories);
    assert(driver && *driver);
    AudioServerPlugInHostInterface host = {0};
    assert((*driver)->Initialize(driver, &host) == noErr);

    microphone = FindEndpoint(CFSTR("local.radiomic.microphone"), kAudioObjectPropertyScopeInput);
    feeder = FindEndpoint(CFSTR("local.radiomic.feeder"), kAudioObjectPropertyScopeOutput);
    Property(microphone.device, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeInput,
             0, NULL, &latency);
    assert(latency > 0);

    FILE *reference = fopen(argv[2], "rb");
    const RadioChannel mic = {0, 0, 1};
    RadioIO *io = RadioIOCreate(Rate, &mic, 1, (RadioChannel){0, 0, 2}, (RadioChannel){0, 1, 2});
    assert(reference && io);
    for (UInt32 client = 1; client <= 2; ++client)
        assert((*driver)->StartIO(driver, microphone.device, client) == noErr);

    Float64 start = 10000;
    for (unsigned fixture = 0; fixture < 5; ++fixture) {
        SetRunning(io, true);
        CheckFixture(io, reference, start, fixture, FixtureFrames);
        SetRunning(io, false);
        start += FixtureFrames;
    }

    SetRunning(io, true);
    CheckFixture(io, reference, start, 1, 6000);
    const Float64 oldSpeech = start + 5900;
    Float32 speech[128];
    Capture(oldSpeech, 1, 64, speech);
    bool audible = false;
    for (size_t i = 0; i < sizeof(speech) / sizeof(speech[0]); ++i)
        if (fabsf(speech[i]) > 0.01f) audible = true;
    assert(audible);
    SetRunning(io, false);
    CheckSilence(oldSpeech);
    SetRunning(io, true);
    CheckSilence(oldSpeech);
    CheckFixture(io, reference, oldSpeech, 1, FixtureFrames);
    SetRunning(io, false);
    CheckSilence(oldSpeech);

    for (UInt32 client = 1; client <= 2; ++client)
        assert((*driver)->StopIO(driver, microphone.device, client) == noErr);
    fclose(reference);
    RadioIODestroy(io);
    assert((*driver)->Release(driver) == 0);
    CFRelease(plugin);

    printf("Two HAL readers matched %zu frames per reader. Maximum PCM16 error %u LSB. Stop and restart returned silence.\n",
           comparedFrames, maximumError);
}
