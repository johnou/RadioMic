#include "RadioMicHistory.h"

#include <string.h>

void RadioMicHistory::Clear()
{
    first_ = 0;
    end_ = 0;
}

void RadioMicHistory::AddReader()
{
    ++readers_;
}

void RadioMicHistory::RemoveReader()
{
    if (--readers_ == 0) {
        Clear();
    }
}

void RadioMicHistory::Append(const unsigned char* pcm, uint32_t count)
{
    while (count != 0) {
        const auto offset = static_cast<uint32_t>(end_ % capacity);
        const auto contiguous = capacity - offset;
        const auto frames = count < contiguous ? count : contiguous;
        auto* dest = samples_ + offset * sizeof(int16_t);
        const auto bytes = frames * sizeof(int16_t);

        if (pcm != nullptr) {
            memcpy(dest, pcm, bytes);
            pcm += bytes;
        } else {
            memset(dest, 0, bytes);
        }

        count -= frames;
        end_ += frames;
    }

    if (end_ - first_ > capacity) {
        first_ = end_ - capacity;
    }
}

void RadioMicHistory::Write(uint64_t now, const void* pcm, uint32_t count)
{
    if (readers_ == 0) {
        return;
    }

    if (end_ == 0 || (end_ <= now && now - end_ >= capacity) ||
        end_ + count > now + maximumLead) {
        first_ = end_ = now;
    } else if (end_ < now) {
        Append(nullptr, static_cast<uint32_t>(now - end_));
    }

    Append(static_cast<const unsigned char*>(pcm), count);
}

void RadioMicHistory::Read(uint64_t frame, void* pcm, uint32_t count) const
{
    auto* dest = static_cast<unsigned char*>(pcm);
    const auto requestedEnd = frame + count;
    const auto first = frame < first_ ? first_ : frame;
    const auto stop = requestedEnd < end_ ? requestedEnd : end_;

    if (first >= stop) {
        memset(dest, 0, count * sizeof(int16_t));
        return;
    }

    const auto leadingBytes = (first - frame) * sizeof(int16_t);
    memset(dest, 0, leadingBytes);
    dest += leadingBytes;
    frame = first;

    while (frame < stop) {
        const auto offset = static_cast<uint32_t>(frame % capacity);
        const auto contiguous = capacity - offset;
        const auto frames = stop - frame < contiguous ? stop - frame : contiguous;
        const auto bytes = frames * sizeof(int16_t);
        memcpy(dest, samples_ + offset * sizeof(int16_t), bytes);
        dest += bytes;
        frame += frames;
    }

    memset(dest, 0, (requestedEnd - stop) * sizeof(int16_t));
}

RadioMicProducerStatus RadioMicHistory::Status(uint64_t now) const
{
    int32_t queued = 0;
    if (end_ != 0 && end_ >= now) {
        queued = static_cast<int32_t>(end_ - now);
    } else if (end_ != 0) {
        const auto deficit = now - end_;
        queued = deficit > maximumLead ? -static_cast<int32_t>(maximumLead) :
            -static_cast<int32_t>(deficit);
    }

    return { queued, RADIOMIC_QUEUE_TARGET_FRAMES, readers_ };
}
