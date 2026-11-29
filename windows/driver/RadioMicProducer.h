#pragma once

#include "RadioMicProtocol.h"

constexpr ULONG RadioMicMaximumDmaBytes = RADIOMIC_SAMPLE_RATE * sizeof(int16_t);

struct RadioMicDmaBuffer {
    LIST_ENTRY link;
    void* address;
    ULONG bytes;
};

void RadioMicAttachCaptureBuffer(RadioMicDmaBuffer* buffer, void* address, ULONG bytes);
void RadioMicDetachCaptureBuffer(RadioMicDmaBuffer* buffer);

NTSTATUS RadioMicCreateProducer(PDRIVER_OBJECT driver);
void RadioMicDeleteProducer();
NTSTATUS RadioMicClaimAdapter(PDEVICE_OBJECT adapter);
void RadioMicSetAdapterReady(PDEVICE_OBJECT adapter, bool ready);
void RadioMicRemoveAdapter(PDEVICE_OBJECT adapter);
void RadioMicClearProducer();

uint64_t RadioMicClockFrame(LARGE_INTEGER qpc);
void RadioMicSetReaderRunning(bool running);
void RadioMicFillCapture(uint64_t frame, void* dma, ULONG size, uint64_t linear, uint64_t bytes);
