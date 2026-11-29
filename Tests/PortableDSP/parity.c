#include "RadioDSP.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// 48 kHz. Two voiced harmonics with a stepped syllable envelope.
// Each fixture starts with a reset and includes the full release and idle tail.
enum { RATE = 48000, FRAMES = 96000, MAX_BLOCK = 1024 };
static const char *cases[] = {"quiet", "loud", "short-pause", "two-phrases", "silence"};

static float inputSample(size_t test, size_t frame) {
    size_t ms = frame / 48;
    int active = ms >= 30 && ms < 230;
    if (test == 2 && ms >= 430 && ms < 650) active = 1;
    if (test == 3 && ms >= 950 && ms < 1180) active = 1;
    if (!active || test == 4) return 0;
    int fundamental = abs((int)(frame % 274) - 137) - 68;
    int harmonic = abs((int)(frame % 61) - 30) - 15;
    float gain = test == 0 ? 0.018f : test == 1 ? 0.85f : 0.22f;
    return (fundamental + harmonic) * gain * ((ms / 37) % 2 ? 1.0f : 0.55f) / 84.0f;
}

static int check(FILE *reference, RadioDSP *dsp, size_t test) {
    float input[MAX_BLOCK], output[MAX_BLOCK];
    const size_t sizes[] = {1, 127, 480, 13, 1024};
    RadioDSPReset(dsp);
    for (size_t offset = 0, block = 0; offset < FRAMES; ++block) {
        size_t n = sizes[block % 5];
        if (n > FRAMES - offset) n = FRAMES - offset;
        for (size_t i = 0; i < n; ++i) input[i] = inputSample(test, offset + i);
#ifdef GENERATE_FROM_1_0_2
        for (size_t i = 0; i < n; ++i) output[i] = RadioDSPProcessSample(dsp, input[i]);
#else
        if (block % 2) {
            RadioDSPProcessBlock(dsp, input, input, n);
            memcpy(output, input, n * sizeof(float));
        } else {
            RadioDSPProcessBlock(dsp, input, output, n);
        }
#endif
        for (size_t i = 0; i < n; ++i) {
            if (!isfinite(output[i]) || fabsf(output[i]) >= 1.0f) return 1;
            int pcm = (int)lroundf(output[i] * 32767.0f);
#ifdef GENERATE_FROM_1_0_2
            unsigned value = (uint16_t)pcm;
            if (fputc(value & 255, reference) == EOF || fputc(value >> 8, reference) == EOF) return 1;
#else
            int lo = fgetc(reference), hi = fgetc(reference);
            int expected = (hi < 128 ? hi : hi - 256) * 256 + lo;
            if (hi == EOF || lo == EOF || abs(pcm - expected) > 2) {
                fprintf(stderr, "%s sample %zu: got %d, expected %d\n", cases[test], offset + i, pcm, expected);
                return 1;
            }
#endif
        }
        offset += n;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
#ifdef GENERATE_FROM_1_0_2
    FILE *reference = fopen(argv[1], "wb");
#else
    FILE *reference = fopen(argv[1], "rb");
#endif
    RadioDSP *dsp = RadioDSPCreate(RATE);
    if (!reference || !dsp) return 2;
#ifndef GENERATE_FROM_1_0_2
    RadioDSPProcessBlock(dsp, NULL, NULL, 0);
#endif
    int result = 0;
    for (size_t test = 0; test < sizeof(cases)/sizeof(*cases); ++test) {
        if (check(reference, dsp, test)) { result = 1; break; }
        puts(cases[test]);
    }
#ifndef GENERATE_FROM_1_0_2
    if (fgetc(reference) != EOF || ferror(reference)) result = 1;
#endif
    RadioDSPDestroy(dsp);
    return fclose(reference) == 0 ? result : 1;
}
