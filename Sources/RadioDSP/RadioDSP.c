#include "RadioDSP.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const double pi = 3.14159265358979323846;

typedef struct {
    double b0, b1, b2, a1, a2;
    double z1, z2;
} Biquad;

struct RadioDSP {
    double sampleRate;
    Biquad micHighPass, micLowPass, presence, speakerHighPass, speakerLowPass;
    double voicePeak, peakRelease;
    double *powerWindow;
    size_t windowFrames, windowIndex;
    double windowPower;
    double startPower, releasePower;
    float thresholdDBFS;
    size_t armFrames, activeFrames, silenceFrames, quietFrames;
    bool armed, clickEnabled;
    float *click;
    size_t clickFrames, clickIndex;
};

static Biquad butterworth(double rate, double cutoff, bool highPass) {
    double k = tan(pi * cutoff / rate);
    double norm = 1.0 / (1.0 + sqrt(2.0) * k + k * k);
    double b0 = highPass ? norm : k * k * norm;
    return (Biquad) {
        .b0 = b0, .b1 = (highPass ? -2.0 : 2.0) * b0, .b2 = b0,
        .a1 = 2.0 * (k * k - 1.0) * norm,
        .a2 = (1.0 - sqrt(2.0) * k + k * k) * norm
    };
}

static Biquad presenceBoost(double rate) {
    // Broad 6.5 dB boost around 1.6 kHz emphasizes consonants.
    double omega = 2.0 * pi * 1600.0 / rate;
    double gain = pow(10.0, 6.5 / 40.0);
    double alpha = sin(omega) / (2.0 * 0.95);
    double norm = 1.0 / (1.0 + alpha / gain);
    return (Biquad) {
        .b0 = (1.0 + alpha * gain) * norm, .b1 = -2.0 * cos(omega) * norm,
        .b2 = (1.0 - alpha * gain) * norm, .a1 = -2.0 * cos(omega) * norm,
        .a2 = (1.0 - alpha / gain) * norm
    };
}

static inline double filter(Biquad *filter, double input) {
    double output = filter->b0 * input + filter->z1;
    double z1 = filter->b1 * input - filter->a1 * output + filter->z2;
    double z2 = filter->b2 * input - filter->a2 * output;
    filter->z1 = fabs(z1) < 1e-28 ? 0.0 : z1;
    filter->z2 = fabs(z2) < 1e-28 ? 0.0 : z2;
    return output;
}

// Original 60 ms release sound. Replace this renderer to change the timbre.
static void renderClick(float *samples, size_t count, double rate) {
    // Switch contacts and their smaller, opposite-polarity rebounds, in milliseconds.
    static const struct { double start, end, level; } contacts[] = {
        { 0.0, 0.55, 1.0 }, { 1.25, 1.60, -0.45 },
        { 43.0, 43.75, -0.88 }, { 45.3, 45.75, 0.38 }
    };
    Biquad highPass = butterworth(rate, 480.0, true);
    Biquad lowPass = butterworth(rate, 2850.0, false);
    uint32_t noiseState = 0x50de0ffu;
    size_t lastGrain = SIZE_MAX;
    double noise = 0.0, peak = 0.0;
    for (size_t i = 0; i < count; i++) {
        double ms = 1000.0 * i / rate;
        size_t grain = (size_t)(6400.0 * i / rate);
        if (grain != lastGrain) {
            noiseState = 1664525u * noiseState + 1013904223u;
            noise = 2.0 * noiseState / UINT32_MAX - 1.0;
            lastGrain = grain;
        }
        double closing = fmax(0.0, fmin(1.0, (42.0 - ms) / 4.0));
        double squelch = 0.60 * fmin(1.0, ms / 1.8) * exp(-ms / 54.0) * closing;
        double scrape = ms >= 43.0 ? 0.24 * exp(-(ms - 43.0) / 4.2) : 0.0;
        double signal = noise * (squelch + scrape);
        for (size_t j = 0; j < sizeof(contacts) / sizeof(contacts[0]); j++) {
            if (ms >= contacts[j].start && ms < contacts[j].end) signal += contacts[j].level;
        }
        double band = filter(&lowPass, filter(&highPass, signal));
        double attack = fmin(1.0, ms / 0.25);
        double tail = fmin(1.0, (count - 1 - i) / (0.002 * rate));
        samples[i] = (float)(attack * tail * band);
        peak = fmax(peak, fabs(samples[i]));
    }
    double gain = 0.075 / peak;
    for (size_t i = 0; i < count; i++) samples[i] *= (float)gain;
}

RadioDSP *RadioDSPCreate(double sampleRate) {
    if (!isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 768000.0) return NULL;
    RadioDSP *dsp = calloc(1, sizeof(*dsp));
    if (!dsp) return NULL;
    dsp->sampleRate = sampleRate;
    dsp->micHighPass = butterworth(sampleRate, 480.0, true);
    dsp->micLowPass = butterworth(sampleRate, 3200.0, false);
    dsp->presence = presenceBoost(sampleRate);
    dsp->speakerHighPass = butterworth(sampleRate, 445.0, true);
    dsp->speakerLowPass = butterworth(sampleRate, 2450.0, false);
    dsp->peakRelease = exp(-1.0 / (0.1 * sampleRate));
    dsp->windowFrames = (size_t)llround(0.005 * sampleRate);
    dsp->armFrames = (size_t)llround(0.035 * sampleRate);
    dsp->clickFrames = (size_t)llround(0.060 * sampleRate);
    dsp->powerWindow = calloc(dsp->windowFrames, sizeof(*dsp->powerWindow));
    dsp->click = calloc(dsp->clickFrames, sizeof(*dsp->click));
    if (!dsp->powerWindow || !dsp->click) {
        RadioDSPDestroy(dsp);
        return NULL;
    }
    renderClick(dsp->click, dsp->clickFrames, sampleRate);
    dsp->clickIndex = dsp->clickFrames;
    RadioDSPConfigure(dsp, true, -42.0f, 0.45);
    return dsp;
}

void RadioDSPDestroy(RadioDSP *dsp) {
    if (!dsp) return;
    free(dsp->click);
    free(dsp->powerWindow);
    free(dsp);
}

void RadioDSPConfigure(RadioDSP *dsp, bool clickEnabled, float startThresholdDBFS, double silenceSeconds) {
    float threshold = fminf(-20.0f, fmaxf(-60.0f, startThresholdDBFS));
    if (threshold != dsp->thresholdDBFS) {
        dsp->thresholdDBFS = threshold;
        dsp->startPower = dsp->windowFrames * pow(10.0, threshold / 10.0);
        dsp->releasePower = dsp->startPower * 0.25;  // 6 dB below start.
    }
    dsp->silenceFrames = (size_t)llround(fmin(2.0, fmax(0.1, silenceSeconds)) * dsp->sampleRate);
    if (!clickEnabled) {
        dsp->armed = false;
        dsp->activeFrames = dsp->quietFrames = 0;
        dsp->clickIndex = dsp->clickFrames;
    }
    dsp->clickEnabled = clickEnabled;
}

void RadioDSPReset(RadioDSP *dsp) {
    dsp->micHighPass.z1 = dsp->micHighPass.z2 = 0;
    dsp->micLowPass.z1 = dsp->micLowPass.z2 = 0;
    dsp->presence.z1 = dsp->presence.z2 = 0;
    dsp->speakerHighPass.z1 = dsp->speakerHighPass.z2 = 0;
    dsp->speakerLowPass.z1 = dsp->speakerLowPass.z2 = 0;
    dsp->voicePeak = 0.0;
    dsp->windowIndex = 0;
    dsp->windowPower = 0;
    memset(dsp->powerWindow, 0, dsp->windowFrames * sizeof(*dsp->powerWindow));
    dsp->armed = false;
    dsp->activeFrames = dsp->quietFrames = 0;
    dsp->clickIndex = dsp->clickFrames;
}

static inline void detectPhrase(RadioDSP *dsp, double input) {
    double power = input * input;
    dsp->windowPower += power - dsp->powerWindow[dsp->windowIndex];
    dsp->powerWindow[dsp->windowIndex] = power;
    if (++dsp->windowIndex == dsp->windowFrames) dsp->windowIndex = 0;
    if (!dsp->clickEnabled) return;
    if (!dsp->armed) {
        dsp->activeFrames = dsp->windowPower >= dsp->startPower ? dsp->activeFrames + 1 : 0;
        if (dsp->activeFrames >= dsp->armFrames) dsp->armed = true;
    } else if (dsp->windowPower >= dsp->releasePower) {
        dsp->quietFrames = 0;
    } else if (++dsp->quietFrames >= dsp->silenceFrames) {
        dsp->clickIndex = 0;
        dsp->armed = false;
        dsp->activeFrames = dsp->quietFrames = 0;
    }
}

static inline float radioVoice(RadioDSP *dsp, double input) {
    double voice = filter(&dsp->micHighPass, input);
    voice = filter(&dsp->micLowPass, voice);
    voice = filter(&dsp->presence, voice);

    // Instantaneous attack retains the first transient. A 100 ms peak release
    // keeps drive on quiet syllables without following individual pitch cycles.
    double peak = fmax(fabs(voice), dsp->voicePeak * dsp->peakRelease);
    dsp->voicePeak = peak < 1e-28 ? 0.0 : peak;
    double reference = fmax(0.012, peak);
    double makeup = 0.52 + 3.75 * peak / (peak + 0.018);
    double compressedPeak = reference * makeup / (1.0 + 5.7 * reference);
    double driven = tanh(2.05 * voice / reference);
    double transmitter = compressedPeak * (driven - 0.11 * driven * driven);

    // Filter the generated harmonics and remove asymmetric drive's DC offset.
    double speaker = filter(&dsp->speakerHighPass, transmitter);
    speaker = filter(&dsp->speakerLowPass, speaker);
    return (float)fmin(0.74, fmax(-0.74, speaker));
}

float RadioDSPProcessSample(RadioDSP *dsp, float monoInput) {
    double input = isfinite(monoInput) ? fmax(-1.0, fmin(1.0, monoInput)) : 0;
    detectPhrase(dsp, input);
    float output = radioVoice(dsp, input);
    if (dsp->clickIndex < dsp->clickFrames) output += dsp->click[dsp->clickIndex++];
    return output;
}
