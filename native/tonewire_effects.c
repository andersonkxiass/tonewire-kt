// SPDX-License-Identifier: MIT
/*
 * Built-in insert effects. See tonewire_effects.h for the contract.
 *
 * Two to begin with, chosen because between them they exercise everything an insert can
 * do and are honest about what music playback usually needs: a room to put it in, and
 * an echo. Both are classic topologies written out here rather than taken from a
 * library, so nothing is vendored and no licence question arises.
 */

#include "tonewire_effects.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

/* ------------------------------------------------------------------ */
/* Reverb — Schroeder/Freeverb topology: parallel damped combs into    */
/* series allpasses, the two channels offset so the room has width.    */
/* ------------------------------------------------------------------ */

#define REVERB_COMBS 8
#define REVERB_ALLPASSES 4

/* Classic Freeverb tunings, in samples at 44.1 kHz; scaled to the real rate at create.
 * They are mutually prime so the comb resonances do not pile up into a ringing pitch. */
static const int REVERB_COMB_TUNING[REVERB_COMBS] = {
    1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617
};
static const int REVERB_ALLPASS_TUNING[REVERB_ALLPASSES] = {556, 441, 341, 225};
/* Offset applied to the right channel so the two sides are decorrelated. */
static const int REVERB_STEREO_SPREAD = 23;

typedef struct {
    float *buffer;
    int length;
    int index;
    float store; /* one-pole lowpass state: this is the "damping" */
} comb;

typedef struct {
    float *buffer;
    int length;
    int index;
} allpass;

typedef struct {
    comb combs[2][REVERB_COMBS];
    allpass allpasses[2][REVERB_ALLPASSES];
    float mix;
    float feedback;
    float damping;
    float width;
} reverb_state;

static float comb_process(comb *c, float input, float feedback, float damping) {
    const float output = c->buffer[c->index];
    /* One-pole lowpass inside the feedback loop: each pass through the comb loses more
     * high end, which is what makes a room sound like a room rather than a pipe. */
    c->store = output * (1.0f - damping) + c->store * damping;
    c->buffer[c->index] = input + c->store * feedback;
    if (++c->index >= c->length) c->index = 0;
    return output;
}

static float allpass_process(allpass *a, float input) {
    const float buffered = a->buffer[a->index];
    const float output = -input + buffered;
    a->buffer[a->index] = input + buffered * 0.5f;
    if (++a->index >= a->length) a->index = 0;
    return output;
}

static void reverb_process(void *state, float *left, float *right, int frames) {
    reverb_state *r = (reverb_state *)state;
    const float mix = r->mix;
    const float dry = 1.0f - mix;
    const float feedback = r->feedback;
    const float damping = r->damping;
    /* width 1 keeps the two sides independent; width 0 folds them together. */
    const float cross = (1.0f - r->width) * 0.5f;

    for (int i = 0; i < frames; i++) {
        /* Both sides are fed the same input, as a real room would be. */
        const float input = (left[i] + right[i]) * 0.015f;
        float wet[2] = {0.0f, 0.0f};

        for (int ch = 0; ch < 2; ch++) {
            for (int c = 0; c < REVERB_COMBS; c++) {
                wet[ch] += comb_process(&r->combs[ch][c], input, feedback, damping);
            }
            for (int a = 0; a < REVERB_ALLPASSES; a++) {
                wet[ch] = allpass_process(&r->allpasses[ch][a], wet[ch]);
            }
        }

        const float wl = wet[0] + (wet[1] - wet[0]) * cross;
        const float wr = wet[1] + (wet[0] - wet[1]) * cross;

        left[i] = left[i] * dry + wl * mix;
        right[i] = right[i] * dry + wr * mix;
    }
}

static void reverb_set_param(void *state, int index, float value) {
    reverb_state *r = (reverb_state *)state;
    switch (index) {
        case TONEWIRE_REVERB_MIX: r->mix = clampf(value, 0.0f, 1.0f); break;
        /* Feedback stops short of 1 — at 1 the combs never decay. */
        case TONEWIRE_REVERB_ROOM_SIZE: r->feedback = 0.7f + clampf(value, 0.0f, 1.0f) * 0.28f; break;
        case TONEWIRE_REVERB_DAMPING: r->damping = clampf(value, 0.0f, 1.0f) * 0.4f; break;
        case TONEWIRE_REVERB_WIDTH: r->width = clampf(value, 0.0f, 1.0f); break;
        default: break;
    }
}

static void reverb_reset(void *state) {
    reverb_state *r = (reverb_state *)state;
    for (int ch = 0; ch < 2; ch++) {
        for (int c = 0; c < REVERB_COMBS; c++) {
            memset(r->combs[ch][c].buffer, 0, (size_t)r->combs[ch][c].length * sizeof(float));
            r->combs[ch][c].store = 0.0f;
        }
        for (int a = 0; a < REVERB_ALLPASSES; a++) {
            memset(r->allpasses[ch][a].buffer, 0, (size_t)r->allpasses[ch][a].length * sizeof(float));
        }
    }
}

static void reverb_destroy(void *state) {
    reverb_state *r = (reverb_state *)state;
    if (!r) return;
    for (int ch = 0; ch < 2; ch++) {
        for (int c = 0; c < REVERB_COMBS; c++) free(r->combs[ch][c].buffer);
        for (int a = 0; a < REVERB_ALLPASSES; a++) free(r->allpasses[ch][a].buffer);
    }
    free(r);
}

static int alloc_line(float **buffer, int *length, int samples) {
    if (samples < 1) samples = 1;
    *buffer = (float *)calloc((size_t)samples, sizeof(float));
    *length = samples;
    return *buffer != NULL;
}

static reverb_state *reverb_create(double sample_rate) {
    reverb_state *r = (reverb_state *)calloc(1, sizeof(reverb_state));
    if (!r) return NULL;

    const double scale = sample_rate / 44100.0;
    for (int ch = 0; ch < 2; ch++) {
        const int spread = ch == 1 ? REVERB_STEREO_SPREAD : 0;
        for (int c = 0; c < REVERB_COMBS; c++) {
            const int samples = (int)((REVERB_COMB_TUNING[c] + spread) * scale);
            if (!alloc_line(&r->combs[ch][c].buffer, &r->combs[ch][c].length, samples)) {
                reverb_destroy(r);
                return NULL;
            }
        }
        for (int a = 0; a < REVERB_ALLPASSES; a++) {
            const int samples = (int)((REVERB_ALLPASS_TUNING[a] + spread) * scale);
            if (!alloc_line(&r->allpasses[ch][a].buffer, &r->allpasses[ch][a].length, samples)) {
                reverb_destroy(r);
                return NULL;
            }
        }
    }

    /* A medium hall at a modest send level — audible, not swamping. */
    r->mix = 0.25f;
    r->feedback = 0.7f + 0.5f * 0.28f;
    r->damping = 0.5f * 0.4f;
    r->width = 1.0f;
    return r;
}

/* ------------------------------------------------------------------ */
/* Delay                                                               */
/* ------------------------------------------------------------------ */

#define DELAY_MAX_MS 2000.0

typedef struct {
    float *line[2];
    int capacity;
    int index;
    double sample_rate;
    int delay_samples;
    float spread;
    float mix;
    float feedback;
} delay_state;

static void delay_process(void *state, float *left, float *right, int frames) {
    delay_state *d = (delay_state *)state;
    const float mix = d->mix;
    const float dry = 1.0f - mix;
    const float feedback = d->feedback;

    /* The right channel reads a little further back, so repeats drift across the image. */
    const int right_delay = d->delay_samples +
        (int)(d->spread * (float)d->delay_samples * 0.5f);

    for (int i = 0; i < frames; i++) {
        const int read_l = (d->index - d->delay_samples + d->capacity * 2) % d->capacity;
        const int read_r = (d->index - right_delay + d->capacity * 2) % d->capacity;

        const float dl = d->line[0][read_l];
        const float dr = d->line[1][read_r];

        d->line[0][d->index] = left[i] + dl * feedback;
        d->line[1][d->index] = right[i] + dr * feedback;

        left[i] = left[i] * dry + dl * mix;
        right[i] = right[i] * dry + dr * mix;

        if (++d->index >= d->capacity) d->index = 0;
    }
}

static void delay_set_param(void *state, int index, float value) {
    delay_state *d = (delay_state *)state;
    switch (index) {
        case TONEWIRE_DELAY_MIX:
            d->mix = clampf(value, 0.0f, 1.0f);
            break;
        case TONEWIRE_DELAY_TIME_MS: {
            const double ms = (double)clampf(value, 1.0f, (float)DELAY_MAX_MS);
            int samples = (int)(ms * d->sample_rate / 1000.0);
            if (samples < 1) samples = 1;
            if (samples > d->capacity - 1) samples = d->capacity - 1;
            d->delay_samples = samples;
            break;
        }
        case TONEWIRE_DELAY_FEEDBACK:
            /* Short of 1, or the line never decays. */
            d->feedback = clampf(value, 0.0f, 0.95f);
            break;
        case TONEWIRE_DELAY_SPREAD:
            d->spread = clampf(value, 0.0f, 1.0f);
            break;
        default:
            break;
    }
}

static void delay_reset(void *state) {
    delay_state *d = (delay_state *)state;
    memset(d->line[0], 0, (size_t)d->capacity * sizeof(float));
    memset(d->line[1], 0, (size_t)d->capacity * sizeof(float));
    d->index = 0;
}

static void delay_destroy(void *state) {
    delay_state *d = (delay_state *)state;
    if (!d) return;
    free(d->line[0]);
    free(d->line[1]);
    free(d);
}

static delay_state *delay_create(double sample_rate) {
    delay_state *d = (delay_state *)calloc(1, sizeof(delay_state));
    if (!d) return NULL;

    d->sample_rate = sample_rate;
    d->capacity = (int)(DELAY_MAX_MS * sample_rate / 1000.0) + 1;
    d->line[0] = (float *)calloc((size_t)d->capacity, sizeof(float));
    d->line[1] = (float *)calloc((size_t)d->capacity, sizeof(float));
    if (!d->line[0] || !d->line[1]) {
        delay_destroy(d);
        return NULL;
    }

    d->mix = 0.25f;
    d->feedback = 0.35f;
    d->spread = 0.0f;
    d->delay_samples = (int)(375.0 * sample_rate / 1000.0); /* a dotted eighth at 120 bpm */
    return d;
}

/* ------------------------------------------------------------------ */
/* Registry                                                            */
/* ------------------------------------------------------------------ */

tonewire_effect *tonewire_effect_create(int type, double sample_rate) {
    if (sample_rate <= 0.0) return NULL;

    tonewire_effect *effect = (tonewire_effect *)calloc(1, sizeof(tonewire_effect));
    if (!effect) return NULL;
    effect->type = type;

    switch (type) {
        case TONEWIRE_EFFECT_REVERB:
            effect->state = reverb_create(sample_rate);
            effect->process = reverb_process;
            effect->set_param = reverb_set_param;
            effect->reset = reverb_reset;
            effect->destroy = reverb_destroy;
            break;
        case TONEWIRE_EFFECT_DELAY:
            effect->state = delay_create(sample_rate);
            effect->process = delay_process;
            effect->set_param = delay_set_param;
            effect->reset = delay_reset;
            effect->destroy = delay_destroy;
            break;
        default:
            free(effect);
            return NULL;
    }

    if (!effect->state) {
        free(effect);
        return NULL;
    }
    return effect;
}

void tonewire_effect_process(tonewire_effect *effect, float *left, float *right, int frames) {
    if (effect && effect->process) effect->process(effect->state, left, right, frames);
}

int tonewire_effect_output_pairs(tonewire_effect *effect) {
    if (!effect || !effect->output_pairs) return 1;
    const int pairs = effect->output_pairs(effect->state);
    return pairs > 0 ? pairs : 1;
}

void tonewire_effect_process_multi(tonewire_effect *effect, float *const *outs, int pairs, int frames) {
    if (!effect) return;
    /* One bus is the overwhelmingly common case and the only one an effect without the
     * optional entry point can serve, so it is answered by the ordinary path rather than
     * requiring every implementation to grow a second one. */
    if (!effect->process_multi || pairs <= 1) {
        tonewire_effect_process(effect, outs[0], outs[1], frames);
        return;
    }
    effect->process_multi(effect->state, outs, pairs, frames);
}

void tonewire_effect_set_param(tonewire_effect *effect, int index, float value) {
    if (effect && effect->set_param) effect->set_param(effect->state, index, value);
}

void tonewire_effect_reset(tonewire_effect *effect) {
    if (effect && effect->reset) effect->reset(effect->state);
}

void tonewire_effect_destroy(tonewire_effect *effect) {
    if (!effect) return;
    if (effect->destroy) effect->destroy(effect->state);
    free(effect);
}
