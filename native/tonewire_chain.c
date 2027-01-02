// SPDX-License-Identifier: MIT
/*
 * See tonewire_chain.h.
 *
 * Mixing a signal with a processed copy of itself only works when the two line up: one
 * that looks ahead (the compressor) is late, and the sum would comb. So every blend here,
 * the chain's mix and each step's bypass, is against a dry copy delayed by the latency the
 * effects report.
 */

#include "tonewire_chain.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Longer blocks are run in pieces this long, which is what bounds the scratch below. */
#define CHAIN_BLOCK 256
/* How long a mix or bypass change takes. */
#define CHAIN_FADE_MS 10.0

/* A stereo delay of `length` frames; with none it passes through. */
typedef struct {
    float *line[2];
    int length, pos;
} dry_line;

typedef struct {
    tonewire_effect *effect;
    dry_line dry;
    float on, on_target; /* 1 heard .. 0 bypassed */
} chain_step;

typedef struct {
    chain_step steps[TONEWIRE_CHAIN_MAX_STEPS];
    int count;
    int latency;
    dry_line dry;
    float mix, mix_target;
    float fade; /* the most a blend moves in one frame */
    float dry_l[CHAIN_BLOCK], dry_r[CHAIN_BLOCK];
    float step_l[CHAIN_BLOCK], step_r[CHAIN_BLOCK];
} chain_state;

static int dry_alloc(dry_line *d, int length) {
    d->length = length;
    if (length <= 0) return 1;
    d->line[0] = (float *)calloc((size_t)length, sizeof(float));
    d->line[1] = (float *)calloc((size_t)length, sizeof(float));
    return d->line[0] && d->line[1];
}

static void dry_clear(dry_line *d) {
    d->pos = 0;
    if (d->length <= 0) return;
    memset(d->line[0], 0, (size_t)d->length * sizeof(float));
    memset(d->line[1], 0, (size_t)d->length * sizeof(float));
}

static void dry_run(dry_line *d, const float *in_l, const float *in_r, float *out_l, float *out_r, int frames) {
    if (d->length <= 0) {
        memcpy(out_l, in_l, (size_t)frames * sizeof(float));
        memcpy(out_r, in_r, (size_t)frames * sizeof(float));
        return;
    }
    for (int i = 0; i < frames; i++) {
        out_l[i] = d->line[0][d->pos];
        out_r[i] = d->line[1][d->pos];
        d->line[0][d->pos] = in_l[i];
        d->line[1][d->pos] = in_r[i];
        if (++d->pos >= d->length) d->pos = 0;
    }
}

/* Blends the dry pair into left/right (the wet), moving `*amount` towards `target`. */
static void blend(float *amount, float target, float step, const float *dry_l, const float *dry_r,
                  float *left, float *right, int frames) {
    float a = *amount;
    if (a == 1.0f && target == 1.0f) return; /* all wet: leave it untouched, to the bit */
    for (int i = 0; i < frames; i++) {
        if (a < target) a = fminf(a + step, target);
        else if (a > target) a = fmaxf(a - step, target);
        left[i] = dry_l[i] + a * (left[i] - dry_l[i]);
        right[i] = dry_r[i] + a * (right[i] - dry_r[i]);
    }
    *amount = a;
}

static void chain_block(chain_state *c, float *left, float *right, int frames) {
    dry_run(&c->dry, left, right, c->dry_l, c->dry_r, frames);
    for (int s = 0; s < c->count; s++) {
        chain_step *step = &c->steps[s];
        /* The dry line runs even while nothing is bypassed: it has to hold the last few
         * frames already when a bypass comes. */
        dry_run(&step->dry, left, right, c->step_l, c->step_r, frames);
        if (step->on == 0.0f && step->on_target == 0.0f) {
            memcpy(left, c->step_l, (size_t)frames * sizeof(float));
            memcpy(right, c->step_r, (size_t)frames * sizeof(float));
            continue;
        }
        tonewire_effect_process(step->effect, left, right, frames);
        blend(&step->on, step->on_target, c->fade, c->step_l, c->step_r, left, right, frames);
    }
    blend(&c->mix, c->mix_target, c->fade, c->dry_l, c->dry_r, left, right, frames);
}

static void chain_process(void *state, float *left, float *right, int frames) {
    chain_state *c = (chain_state *)state;
    for (int done = 0; done < frames; done += CHAIN_BLOCK) {
        const int n = frames - done < CHAIN_BLOCK ? frames - done : CHAIN_BLOCK;
        chain_block(c, left + done, right + done, n);
    }
}

static void chain_set_param(void *state, int index, float value) {
    chain_state *c = (chain_state *)state;
    if (index < 0) return;
    if (index < 256) {
        if (index == TONEWIRE_CHAIN_MIX) c->mix_target = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
        return;
    }
    const int s = (index >> 8) - 1;
    const int param = index & 255;
    if (s >= c->count) return;
    chain_step *step = &c->steps[s];
    if (param != 255) {
        tonewire_effect_set_param(step->effect, param, value);
        return;
    }
    const float target = value >= 0.5f ? 0.0f : 1.0f;
    /* It slept through everything since it was bypassed: wake it without that old tail. */
    if (target == 1.0f && step->on == 0.0f) tonewire_effect_reset(step->effect);
    step->on_target = target;
}

static void chain_reset(void *state) {
    chain_state *c = (chain_state *)state;
    dry_clear(&c->dry);
    c->mix = c->mix_target;
    for (int s = 0; s < c->count; s++) {
        chain_step *step = &c->steps[s];
        tonewire_effect_reset(step->effect);
        dry_clear(&step->dry);
        step->on = step->on_target;
    }
}

static int chain_latency(void *state) { return ((chain_state *)state)->latency; }

static void chain_destroy(void *state) {
    chain_state *c = (chain_state *)state;
    if (!c) return;
    for (int s = 0; s < c->count; s++) {
        tonewire_effect_destroy(c->steps[s].effect);
        free(c->steps[s].dry.line[0]);
        free(c->steps[s].dry.line[1]);
    }
    free(c->dry.line[0]);
    free(c->dry.line[1]);
    free(c);
}

tonewire_effect *tonewire_chain_create(const int *types, int count, const int *param_indices,
                                       const float *param_values, int param_count, double sample_rate) {
    if (!types || count < 1 || count > TONEWIRE_CHAIN_MAX_STEPS || sample_rate <= 0.0) return NULL;
    if (param_count > 0 && (!param_indices || !param_values)) return NULL;

    chain_state *c = (chain_state *)calloc(1, sizeof(chain_state));
    tonewire_effect *effect = (tonewire_effect *)calloc(1, sizeof(tonewire_effect));
    int ok = c && effect;
    for (int s = 0; ok && s < count; s++) {
        chain_step *step = &c->steps[s];
        c->count = s + 1; /* so that destroy reaches a step that is only half made */
        step->effect = tonewire_effect_create(types[s], sample_rate);
        const int latency = tonewire_effect_latency(step->effect);
        ok = step->effect && dry_alloc(&step->dry, latency);
        step->on_target = 1.0f;
        c->latency += latency;
    }
    if (!ok || !dry_alloc(&c->dry, c->latency)) {
        chain_destroy(c);
        free(effect);
        return NULL;
    }
    c->mix_target = 1.0f;
    c->fade = (float)(1000.0 / (CHAIN_FADE_MS * sample_rate));

    for (int i = 0; i < param_count; i++) chain_set_param(c, param_indices[i], param_values[i]);
    /* Settle on those settings, rather than gliding to them from the defaults. */
    chain_reset(c);

    effect->state = c;
    effect->type = TONEWIRE_EFFECT_CHAIN;
    effect->process = chain_process;
    effect->set_param = chain_set_param;
    effect->reset = chain_reset;
    effect->destroy = chain_destroy;
    effect->latency = chain_latency;
    return effect;
}
