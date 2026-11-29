#pragma once
#include <CoreAudio/CoreAudio.h>
#include <stdbool.h>
#include <stdint.h>
#include "RadioListener.h"

typedef struct RadioIO RadioIO;
typedef struct {
    uint32_t bufferIndex;
    uint32_t channelIndex;
    uint32_t channelsInBuffer;
} RadioChannel;

RadioIO * _Nullable RadioIOCreate(double sampleRate, const RadioChannel * _Nonnull mic, uint32_t micCount,
                       RadioChannel left, RadioChannel right);
void RadioIOSetControls(RadioIO * _Nonnull io, float sensitivityDB, uint32_t silenceMS, bool clickEnabled);
// Serialize pause/resume calls on the control side. Resuming starts a fresh phrase.
void RadioIOSetPaused(RadioIO * _Nonnull io, bool paused);
// Destroy only after unregistering the IOProc.
void RadioIODestroy(RadioIO * _Nullable io);

OSStatus RadioIOCallback(AudioObjectID device, const AudioTimeStamp * _Nonnull now,
                         const AudioBufferList * _Nonnull input, const AudioTimeStamp * _Nonnull inputTime,
                         AudioBufferList * _Nonnull output, const AudioTimeStamp * _Nonnull outputTime, void * _Nullable context);
