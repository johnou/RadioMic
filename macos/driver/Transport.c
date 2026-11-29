#include "Transport.h"

#include <mach/mach_time.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

enum { kRingFrames = 16384 };
_Static_assert((kRingFrames & (kRingFrames - 1)) == 0, "Ring capacity must be a power of two");
_Static_assert(kRadioMicChannels * sizeof(Float32) == sizeof(uint64_t),
               "One word holds one interleaved stereo frame");
_Static_assert(__atomic_always_lock_free(sizeof(uint64_t), 0), "Ring words must be lock-free");

typedef struct {
    _Atomic uint64_t revision;
    _Atomic uint64_t epoch;
    _Atomic uint64_t frame;
    _Atomic uint64_t samples;
} RingFrame;

static RingFrame gRing[kRingFrames];
static _Atomic uint64_t gFeederState;
static atomic_flag gWriting = ATOMIC_FLAG_INIT;
static UInt64 gAnchor;
static Float64 gTicksPerFrame;

OSStatus TransportInitialize(void)
{
    mach_timebase_info_data_t timebase;
    if (mach_timebase_info(&timebase) != KERN_SUCCESS || timebase.numer == 0 || timebase.denom == 0)
        return kAudioHardwareUnspecifiedError;

    // One monotonic sample timeline survives either device stopping or starting IO.
    gTicksPerFrame = (1e9 / kRadioMicRate) * timebase.denom / timebase.numer;
    gAnchor = mach_absolute_time();
    return noErr;
}

void TransportSetFeederRunning(bool running)
{
    // Lifecycle calls are serialized. The low bit is running, the rest identify the epoch.
    uint64_t state = atomic_load(&gFeederState);
    atomic_store(&gFeederState, ((state & ~UINT64_C(1)) + 2) | (uint64_t)running);
}

void TransportZeroTimeStamp(Float64 *sample, UInt64 *host, UInt64 *seed)
{
    UInt64 elapsed = mach_absolute_time() - gAnchor;
    Float64 ticksPerPeriod = kRadioMicClockPeriod * gTicksPerFrame;
    UInt64 period = (UInt64)(elapsed / ticksPerPeriod);
    *sample = (Float64)period * kRadioMicClockPeriod;
    *host = gAnchor + (UInt64)(*sample * gTicksPerFrame);
    *seed = 1;
}

static bool FrameAtTime(const AudioTimeStamp *time, int64_t *outFrame)
{
    Float64 sample;
    if (time->mFlags & kAudioTimeStampSampleTimeValid) {
        sample = time->mSampleTime;
    } else if (time->mFlags & kAudioTimeStampHostTimeValid) {
        sample = time->mHostTime >= gAnchor
            ? (time->mHostTime - gAnchor) / gTicksPerFrame
            : -(Float64)(gAnchor - time->mHostTime) / gTicksPerFrame;
    } else {
        return false;
    }

    // The bounds also exclude NaN and leave headroom for rounding and frame counts.
    if (!(sample >= -0x1p52 && sample <= 0x1p52))
        return false;
    *outFrame = (int64_t)(sample >= 0 ? sample + 0.5 : sample - 0.5);
    return true;
}

static RingFrame *Slot(uint64_t frame)
{
    return &gRing[frame & (kRingFrames - 1)];
}

void TransportRead(const AudioTimeStamp *time, UInt32 frames, void *buffer)
{
    uint64_t epoch = atomic_load(&gFeederState);
    int64_t first;
    size_t bytes = (size_t)frames * sizeof(uint64_t);
    memset(buffer, 0, bytes);
    if (!(epoch & 1) || !FrameAtTime(time, &first))
        return;

    // The read offset absorbs scheduling differences between the aggregate and the recorders.
    first -= kRadioMicInputLatency;
    for (UInt32 i = 0; i < frames; ++i) {
        int64_t frame = first + i;
        if (frame < 0)
            continue;

        RingFrame *slot = Slot((uint64_t)frame);
        uint64_t revision = atomic_load(&slot->revision);
        if ((revision & 1) || atomic_load(&slot->epoch) != epoch ||
            atomic_load(&slot->frame) != (uint64_t)frame)
            continue;

        uint64_t samples = atomic_load(&slot->samples);
        if (atomic_load(&slot->revision) == revision)
            memcpy((char *)buffer + (size_t)i * sizeof(samples), &samples, sizeof(samples));
    }

    if (atomic_load(&gFeederState) != epoch)
        memset(buffer, 0, bytes);
}

void TransportWrite(const AudioTimeStamp *time, UInt32 frames, const void *buffer)
{
    uint64_t epoch = atomic_load(&gFeederState);
    int64_t first;
    if (!(epoch & 1) || !FrameAtTime(time, &first))
        return;

    // HAL supplies one mixed stream. Drop an overlapping callback without waiting.
    if (atomic_flag_test_and_set_explicit(&gWriting, memory_order_acquire))
        return;

    UInt32 skip = frames > kRingFrames ? frames - kRingFrames : 0;
    for (UInt32 i = skip; i < frames; ++i) {
        int64_t frame = first + i;
        if (frame < 0)
            continue;

        uint64_t samples;
        memcpy(&samples, (const char *)buffer + (size_t)i * sizeof(samples), sizeof(samples));

        RingFrame *slot = Slot((uint64_t)frame);
        uint64_t revision = atomic_load(&slot->revision);
        // The ordered revision brackets the atomic tag and stereo payload as one publication.
        atomic_store(&slot->revision, revision + 1);
        atomic_store(&slot->epoch, epoch);
        atomic_store(&slot->frame, (uint64_t)frame);
        atomic_store(&slot->samples, samples);
        atomic_store(&slot->revision, revision + 2);
    }
    atomic_flag_clear_explicit(&gWriting, memory_order_release);
}
