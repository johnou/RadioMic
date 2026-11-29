#ifndef RADIOMIC_DRIVER_TRANSPORT_H
#define RADIOMIC_DRIVER_TRANSPORT_H

#include <CoreAudio/AudioServerPlugIn.h>
#include <stdbool.h>

enum {
    kRadioMicRate = 48000,
    kRadioMicChannels = 2,
    kRadioMicInputLatency = 2048,
    kRadioMicClockPeriod = 16384
};

OSStatus TransportInitialize(void);
void TransportSetFeederRunning(bool running);
void TransportZeroTimeStamp(Float64 *sample, UInt64 *host, UInt64 *seed);
void TransportRead(const AudioTimeStamp *time, UInt32 frames, void *buffer);
void TransportWrite(const AudioTimeStamp *time, UInt32 frames, const void *buffer);

#endif
