#pragma once

#include "RadioMicProtocol.h"

class RadioMicHistory {
public:
    static constexpr uint32_t capacity = 16384;
    static constexpr uint32_t maximumLead = 9600;

    void Clear();
    void AddReader();
    void RemoveReader();
    void Write(uint64_t now, const void* pcm, uint32_t count);
    void Read(uint64_t frame, void* pcm, uint32_t count) const;
    RadioMicProducerStatus Status(uint64_t now) const;

private:
    void Append(const unsigned char* pcm, uint32_t count);

    unsigned char samples_[capacity * sizeof(int16_t)];
    uint64_t first_;
    uint64_t end_;
    uint32_t readers_;
};
