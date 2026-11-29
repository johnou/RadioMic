#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { kRate = 48000, kChannels = 2 };

static void Check(OSStatus status, const char *operation)
{
    if (status != noErr) {
        UInt32 code = CFSwapInt32HostToBig((UInt32)status);
        fprintf(stderr, "%.4s (%d) while %s\n", (const char *)&code, status, operation);
        exit(EXIT_FAILURE);
    }
}

static AudioObjectPropertyAddress Address(AudioObjectPropertySelector selector,
                                          AudioObjectPropertyScope scope)
{
    return (AudioObjectPropertyAddress){ selector, scope, kAudioObjectPropertyElementMain };
}

static AudioObjectID FindDevice(CFStringRef uid)
{
    AudioObjectPropertyAddress address = Address(kAudioHardwarePropertyTranslateUIDToDevice,
                                                 kAudioObjectPropertyScopeGlobal);
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    Check(AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(uid), &uid,
                                     &size, &device), "resolving device UID");
    if (device == kAudioObjectUnknown) {
        CFShow(uid);
        fputs("RadioMic device not found\n", stderr);
        exit(EXIT_FAILURE);
    }
    return device;
}

static unsigned Width(AudioObjectID device, AudioObjectPropertyScope scope)
{
    AudioObjectPropertyAddress address = Address(kAudioDevicePropertyStreamConfiguration, scope);
    UInt32 size;
    Check(AudioObjectGetPropertyDataSize(device, &address, 0, NULL, &size), "sizing stream list");
    AudioBufferList *list = malloc(size);
    if (!list)
        exit(EXIT_FAILURE);
    Check(AudioObjectGetPropertyData(device, &address, 0, NULL, &size, list), "reading stream list");
    unsigned channels = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i)
        channels += list->mBuffers[i].mNumberChannels;
    free(list);
    return channels;
}

static bool IsListed(AudioObjectID device)
{
    AudioObjectPropertyAddress address = Address(kAudioHardwarePropertyDevices,
                                                 kAudioObjectPropertyScopeGlobal);
    UInt32 size;
    Check(AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, NULL, &size),
          "sizing public device list");
    AudioObjectID *ids = malloc(size);
    if (!ids)
        exit(EXIT_FAILURE);
    Check(AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, NULL, &size, ids),
          "reading public device list");
    bool listed = false;
    for (size_t i = 0; i < size / sizeof(*ids); ++i)
        listed |= ids[i] == device;
    free(ids);
    return listed;
}

static void DiscoverDevice(CFStringRef uid, bool input)
{
    AudioObjectID device = FindDevice(uid);
    AudioObjectPropertyAddress address = Address(kAudioDevicePropertyNominalSampleRate,
                                                 kAudioObjectPropertyScopeGlobal);
    Float64 rate = 0;
    UInt32 size = sizeof(rate);
    Check(AudioObjectGetPropertyData(device, &address, 0, NULL, &size, &rate), "reading sample rate");
    unsigned inputs = Width(device, kAudioObjectPropertyScopeInput);
    unsigned outputs = Width(device, kAudioObjectPropertyScopeOutput);
    bool listed = IsListed(device);
    printf("%s: ID %u, %.0f Hz, %u input channels, %u output channels, %s\n",
           input ? "RadioMic Microphone" : "RadioMic Feeder",
           device, rate, inputs, outputs, listed ? "public" : "hidden");
    if (rate != kRate || inputs != (input ? kChannels : 0) ||
        outputs != (input ? 0 : kChannels) || listed != input)
        exit(EXIT_FAILURE);
}

typedef struct {
    Float32 *frames;
    size_t capacity;
    size_t used;
    uint32_t phase;
} Probe;

static OSStatus Tone(AudioObjectID device, const AudioTimeStamp *now,
                     const AudioBufferList *input, const AudioTimeStamp *inputTime,
                     AudioBufferList *output, const AudioTimeStamp *outputTime, void *context)
{
    (void)device;
    (void)now;
    (void)input;
    (void)inputTime;
    (void)outputTime;
    Probe *probe = context;
    if (!output || output->mNumberBuffers != 1 || !output->mBuffers[0].mData ||
        output->mBuffers[0].mNumberChannels != kChannels)
        return noErr;

    Float32 *samples = output->mBuffers[0].mData;
    UInt32 frames = output->mBuffers[0].mDataByteSize / (kChannels * sizeof(Float32));
    for (UInt32 i = 0; i < frames; ++i) {
        float seconds = (float)probe->phase / kRate;
        *samples++ = 0.3f * sinf(6.283185307f * 440.0f * seconds);
        *samples++ = 0.2f * sinf(6.283185307f * 670.0f * seconds);
        probe->phase = (probe->phase + 1) % kRate;
    }
    return noErr;
}

static OSStatus Record(AudioObjectID device, const AudioTimeStamp *now,
                       const AudioBufferList *input, const AudioTimeStamp *inputTime,
                       AudioBufferList *output, const AudioTimeStamp *outputTime, void *context)
{
    (void)device;
    (void)now;
    (void)inputTime;
    (void)output;
    (void)outputTime;
    Probe *probe = context;
    if (!input || input->mNumberBuffers != 1 || !input->mBuffers[0].mData ||
        input->mBuffers[0].mNumberChannels != kChannels)
        return noErr;

    size_t sampleCount = input->mBuffers[0].mDataByteSize / sizeof(Float32);
    if (sampleCount > probe->capacity - probe->used)
        sampleCount = probe->capacity - probe->used;
    memcpy(probe->frames + probe->used, input->mBuffers[0].mData, sampleCount * sizeof(Float32));
    probe->used += sampleCount;
    return noErr;
}

static void WriteLE(FILE *file, UInt32 value, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        fputc(value & 0xFF, file);
        value >>= 8;
    }
}

static bool SaveWave(const char *path, const Probe *probe)
{
    FILE *file = fopen(path, "wb");
    if (!file) {
        perror(path);
        return false;
    }
    UInt32 bytes = (UInt32)(probe->used * sizeof(int16_t));
    fwrite("RIFF", 1, 4, file);
    WriteLE(file, 36 + bytes, 4);
    fwrite("WAVEfmt ", 1, 8, file);
    WriteLE(file, 16, 4);
    WriteLE(file, 1, 2);
    WriteLE(file, kChannels, 2);
    WriteLE(file, kRate, 4);
    WriteLE(file, kRate * kChannels * sizeof(int16_t), 4);
    WriteLE(file, kChannels * sizeof(int16_t), 2);
    WriteLE(file, 16, 2);
    fwrite("data", 1, 4, file);
    WriteLE(file, bytes, 4);
    double square[kChannels] = {0};
    for (size_t i = 0; i < probe->used; ++i) {
        Float32 sample = fminf(1.0f, fmaxf(-1.0f, probe->frames[i]));
        WriteLE(file, (uint16_t)lrintf(sample * INT16_MAX), sizeof(int16_t));
        square[i % kChannels] += sample * sample;
    }
    bool failed = ferror(file);
    if (fclose(file) != 0 || failed) {
        perror(path);
        return false;
    }
    size_t frames = probe->used / kChannels;
    printf("%s: %zu frames, left RMS %.6f, right RMS %.6f\n", path, frames,
           sqrt(square[0] / frames), sqrt(square[1] / frames));
    return true;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    CFStringRef microphone = CFSTR("local.radiomic.microphone");
    CFStringRef feeder = CFSTR("local.radiomic.feeder");
    if (argc == 1 || (argc == 2 && strcmp(argv[1], "discover") == 0)) {
        DiscoverDevice(microphone, true);
        DiscoverDevice(feeder, false);
        return EXIT_SUCCESS;
    }

    bool record = argc == 4 && strcmp(argv[1], "record") == 0;
    bool tone = argc == 3 && strcmp(argv[1], "tone") == 0;
    if (!record && !tone) {
        fprintf(stderr, "Usage: %s discover | tone SECONDS | record PATH SECONDS\n", argv[0]);
        return EXIT_FAILURE;
    }
    char *end;
    unsigned long duration = strtoul(argv[argc - 1], &end, 10);
    if (*end || duration < 1 || duration > 120) {
        fputs("Duration must be an integer between 1 and 120 seconds\n", stderr);
        return EXIT_FAILURE;
    }

    AudioObjectID device = FindDevice(record ? microphone : feeder);
    Probe probe = {0};
    if (record) {
        probe.capacity = (duration + 1) * kRate * kChannels;
        probe.frames = calloc(probe.capacity, sizeof(*probe.frames));
        if (!probe.frames)
            return EXIT_FAILURE;
    }
    AudioDeviceIOProcID io;
    Check(AudioDeviceCreateIOProcID(device, record ? Record : Tone, &probe, &io), "creating IOProc");
    Check(AudioDeviceStart(device, io), "starting IOProc");
    puts(record ? "Recording RadioMic Microphone" : "Writing tone to hidden RadioMic Feeder");
    sleep((unsigned)duration);
    Check(AudioDeviceStop(device, io), "stopping IOProc");
    Check(AudioDeviceDestroyIOProcID(device, io), "destroying IOProc");

    bool success = !record;
    if (record) {
        if (probe.used)
            success = SaveWave(argv[2], &probe);
        else
            fputs("RadioMic record callback returned no frames\n", stderr);
        free(probe.frames);
    }
    return success ? EXIT_SUCCESS : EXIT_FAILURE;
}
