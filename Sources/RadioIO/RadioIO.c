#include "RadioIO.h"
#include "RadioDSP.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2 && ATOMIC_INT_LOCK_FREE == 2,
               "Audio callback needs lock-free controls");

typedef struct {
    RadioChannel address;
    const float *samples;
} MicChannel;

struct RadioIO {
    RadioDSP *dsp;
    RadioChannel left, right;
    atomic_ullong controls;
    atomic_uint routeGeneration;
    unsigned int renderedGeneration;
    unsigned long long appliedControls;
    double nextSampleTime;
    bool missingSampleTime;
    uint32_t micCount;
    MicChannel mic[];
};

RadioIO *RadioIOCreate(double sampleRate, const RadioChannel *mic, uint32_t micCount,
                       RadioChannel left, RadioChannel right) {
    if (!mic || !micCount) return NULL;
    RadioIO *io = calloc(1, sizeof(RadioIO) + micCount * sizeof(MicChannel));
    if (!io) return NULL;
    io->dsp = RadioDSPCreate(sampleRate);
    if (!io->dsp) {
        free(io);
        return NULL;
    }
    io->micCount = micCount;
    for (uint32_t i = 0; i < micCount; ++i) io->mic[i].address = mic[i];
    io->left = left;
    io->right = right;
    io->nextSampleTime = NAN;
    atomic_init(&io->controls, 0);
    atomic_init(&io->routeGeneration, 0);
    io->appliedControls = ~0ULL;
    RadioIOSetControls(io, -42, 450, true);
    return io;
}

void RadioIOSetControls(RadioIO *io, float sensitivityDB, uint32_t silenceMS, bool clickEnabled) {
    uint32_t thresholdBits;
    memcpy(&thresholdBits, &sensitivityDB, sizeof(thresholdBits));
    unsigned long long packed = (unsigned long long)thresholdBits << 32
                              | (unsigned long long)(silenceMS & 0x7FFFFFFFU) << 1 | clickEnabled;
    atomic_store_explicit(&io->controls, packed, memory_order_relaxed);
}

void RadioIOSetPaused(RadioIO *io, bool paused) {
    unsigned int generation = atomic_load_explicit(&io->routeGeneration, memory_order_relaxed);
    if ((generation & 1U) != paused) {
        atomic_store_explicit(&io->routeGeneration, generation + 1, memory_order_relaxed);
    }
}

void RadioIODestroy(RadioIO *io) {
    if (!io) return;
    RadioDSPDestroy(io->dsp);
    free(io);
}

static void applyControls(RadioIO *io) {
    unsigned long long packed = atomic_load_explicit(&io->controls, memory_order_relaxed);
    if (packed == io->appliedControls) return;
    uint32_t thresholdBits = (uint32_t)(packed >> 32);
    float threshold;
    memcpy(&threshold, &thresholdBits, sizeof(threshold));
    RadioDSPConfigure(io->dsp, packed & 1, threshold, ((uint32_t)packed >> 1) / 1000.0);
    io->appliedControls = packed;
}

static float *channelData(const AudioBufferList *list, RadioChannel address, size_t *frames) {
    if (!list || address.bufferIndex >= list->mNumberBuffers) return NULL;
    const AudioBuffer *buffer = &list->mBuffers[address.bufferIndex];
    if (!buffer->mData || address.channelsInBuffer != buffer->mNumberChannels
        || address.channelIndex >= buffer->mNumberChannels) return NULL;
    size_t stride = buffer->mNumberChannels * sizeof(float);
    if (buffer->mDataByteSize == 0 || buffer->mDataByteSize % stride) return NULL;
    size_t count = buffer->mDataByteSize / stride;
    if (*frames != 0 && count != *frames) return NULL;
    *frames = count;
    return (float *)buffer->mData + address.channelIndex;
}

OSStatus RadioIOCallback(AudioObjectID device, const AudioTimeStamp *now,
                         const AudioBufferList *input, const AudioTimeStamp *inputTime,
                         AudioBufferList *output, const AudioTimeStamp *outputTime, void *context) {
    RadioIO *io = context;
    // HAL zeroes every output buffer before entry, including channels we do not own.
    unsigned int generation = atomic_load_explicit(&io->routeGeneration, memory_order_relaxed);
    if (generation & 1U) return noErr;
    if (io->renderedGeneration != generation) {
        RadioDSPReset(io->dsp);
        io->nextSampleTime = NAN;
        io->renderedGeneration = generation;
    }
    size_t frames = 0;
    float *left = channelData(output, io->left, &frames);
    float *right = channelData(output, io->right, &frames);
    if (!left || !right) goto discontinuity;
    for (uint32_t i = 0; i < io->micCount; ++i) {
        io->mic[i].samples = channelData(input, io->mic[i].address, &frames);
        if (!io->mic[i].samples) goto discontinuity;
    }

    if (inputTime->mFlags & kAudioTimeStampSampleTimeValid) {
        if (io->missingSampleTime ||
            (isfinite(io->nextSampleTime) && fabs(inputTime->mSampleTime - io->nextSampleTime) > 0.5)) {
            RadioDSPReset(io->dsp);
        }
        io->missingSampleTime = false;
        io->nextSampleTime = inputTime->mSampleTime + frames;
    } else {
        if (isfinite(io->nextSampleTime)) RadioDSPReset(io->dsp);
        io->missingSampleTime = true;
        io->nextSampleTime = NAN;
    }
    applyControls(io);
    float scale = 1.0f / io->micCount;
    for (size_t frame = 0; frame < frames; ++frame) {
        float mono = 0;
        for (uint32_t i = 0; i < io->micCount; ++i) {
            mono += io->mic[i].samples[frame * io->mic[i].address.channelsInBuffer];
        }
        float voice = RadioDSPProcessSample(io->dsp, mono * scale);
        left[frame * io->left.channelsInBuffer] = voice;
        right[frame * io->right.channelsInBuffer] = voice;
    }
    return noErr;

discontinuity:
    // A vanished mic is never interpreted as the end of a phrase.
    RadioDSPReset(io->dsp);
    io->nextSampleTime = NAN;
    return noErr;
}
