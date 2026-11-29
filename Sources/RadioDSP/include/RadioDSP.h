#ifndef RADIO_DSP_H
#define RADIO_DSP_H

#include <stdbool.h>

typedef struct RadioDSP RadioDSP;

// Create and destroy outside the device callback.
RadioDSP *RadioDSPCreate(double sampleRate);
void RadioDSPDestroy(RadioDSP *dsp);

// Call only from the processing thread, or while stopped. No allocation.
// Defaults: click enabled, -42 dBFS RMS start threshold, 0.45 s silence.
void RadioDSPConfigure(RadioDSP *dsp, bool clickEnabled, float startThresholdDBFS, double silenceSeconds);
float RadioDSPProcessSample(RadioDSP *dsp, float monoInput);
void RadioDSPReset(RadioDSP *dsp);

#endif
