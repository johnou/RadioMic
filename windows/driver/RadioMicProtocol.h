#pragma once

#ifdef RADIOMIC_KERNEL
// Use MSVC fixed-width types without loading the user-mode CRT in a WDK driver.
typedef signed __int16 int16_t;
typedef signed __int32 int32_t;
typedef unsigned __int32 uint32_t;
typedef unsigned __int64 uint64_t;
#else
#include <stdint.h>
#endif

#define RADIOMIC_PRODUCER_PATH L"\\\\.\\RadioMicProducer"
#define RADIOMIC_SAMPLE_RATE 48000u
#define RADIOMIC_MAX_WRITE_FRAMES 4800u
#define RADIOMIC_QUEUE_TARGET_FRAMES 960u

#define RADIOMIC_IOCTL_CLEAR 0x0022A000u
#define RADIOMIC_IOCTL_STATUS 0x0022A004u

typedef struct RadioMicProducerStatus {
    int32_t queued_frames;
    uint32_t target_frames;
    uint32_t active_capture_streams;
} RadioMicProducerStatus;
