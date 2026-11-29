#pragma once

#include <stdint.h>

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
