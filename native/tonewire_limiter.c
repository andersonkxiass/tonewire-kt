// SPDX-License-Identifier: MIT
#include "tonewire_limiter.h"
#include <math.h>

void tonewire_limiter_init(tonewire_limiter *lim, double sample_rate, float ceiling_db, float release_ms) {
    lim->ceiling = powf(10.f, ceiling_db / 20.f);
    const double samples = sample_rate * release_ms / 1000.0;
    lim->release = samples > 1 ? (float)exp(-1.0 / samples) : 0.f;
    lim->gain = 1.f;
    lim->lowest = 1.f;
}

void tonewire_limiter_process(tonewire_limiter *lim, float *left, float *right, int frames) {
    float gain = lim->gain, lowest = lim->lowest;
    const float ceiling = lim->ceiling, release = lim->release;
    for (int i = 0; i < frames; i++) {
        float peak = fabsf(left[i]);
        if (right) {
            const float r = fabsf(right[i]);
            if (r > peak) peak = r;
        }
        /* Recover towards unity, then never let this sample through above the ceiling. */
        gain = 1.f - (1.f - gain) * release;
        if (peak * gain > ceiling) gain = ceiling / peak;
        if (gain < lowest) lowest = gain;
        left[i] *= gain;
        if (right) right[i] *= gain;
    }
    lim->gain = gain;
    lim->lowest = lowest;
}

float tonewire_limiter_take_reduction_db(tonewire_limiter *lim) {
    const float lowest = lim->lowest;
    lim->lowest = lim->gain;
    return lowest >= 1.f ? 0.f : -20.f * log10f(lowest);
}
