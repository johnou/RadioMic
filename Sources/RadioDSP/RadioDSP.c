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
    Biquad highPass, lowPass;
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
    uint32_t noiseState = 0x50de0ffu;
    double duration = (double)(count - 1) / rate;
    for (size_t i = 0; i < count; i++) {
        double t = (double)i / rate;
        double attack = fmin(1.0, t / 0.0015);
        double tail = fmin(1.0, (duration - t) / 0.006);
        noiseState = 1664525u * noiseState + 1013904223u;
        double noise = ((double)noiseState / UINT32_MAX) * 2.0 - 1.0;
        double chirp = sin(2.0 * pi * (1470.0 * t - 6200.0 * t * t));
        double body = 0.052 * exp(-t / 0.017) * chirp;
        double transient = 0.025 * exp(-t / 0.006) * noise;
        samples[i] = (float)(attack * tail * (body + transient));
    }
}

RadioDSP *RadioDSPCreate(double sampleRate) {
    if (!isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 768000.0) return NULL;
    RadioDSP *dsp = calloc(1, sizeof(*dsp));
    if (!dsp) return NULL;
    dsp->sampleRate = sampleRate;
    dsp->highPass = butterworth(sampleRate, 300.0, true);
    dsp->lowPass = butterworth(sampleRate, 3000.0, false);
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
    dsp->highPass.z1 = dsp->highPass.z2 = 0;
    dsp->lowPass.z1 = dsp->lowPass.z2 = 0;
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

float RadioDSPProcessSample(RadioDSP *dsp, float monoInput) {
    double input = isfinite(monoInput) ? fmax(-1.0, fmin(1.0, monoInput)) : 0;
    detectPhrase(dsp, input);
    double voice = filter(&dsp->lowPass, filter(&dsp->highPass, input));
    float output = (float)(0.8 * tanh(1.6 * voice));
    if (dsp->clickIndex < dsp->clickFrames) output += dsp->click[dsp->clickIndex++];
    return output;
}
