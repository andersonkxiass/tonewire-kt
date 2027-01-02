// SPDX-License-Identifier: MIT
/*
 * tonewire_chain - several built-in effects run in order as one.
 *
 * A chain is a tonewire_effect like any other, so it goes wherever one goes: in an engine
 * insert to be heard, or on its own over buffers to be exported. Being the same object in
 * both is the point: what was previewed is what is rendered, sample for sample.
 *
 * Which effects are in it, and in what order, is fixed when it is made; to change that,
 * make another and put it in the same slot. Everything else is a parameter, reached by
 * the one index every effect's set_param takes.
 */
#ifndef TONEWIRE_CHAIN_H
#define TONEWIRE_CHAIN_H

#include "tonewire_effects.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TONEWIRE_CHAIN_MAX_STEPS 16

/*
 * Parameter indices. Mirrored by EffectChain in Kotlin.
 *
 * The chain's own are under 256. Those of the effect at `step` follow, 256 a step, with
 * the last of each step's being its bypass.
 */
enum {
    /* 0 the input (delayed to line up) .. 1 the processed signal, the default. */
    TONEWIRE_CHAIN_MIX = 0
};
#define TONEWIRE_CHAIN_PARAM(step, param) ((((step) + 1) << 8) | (param))
/* 0.5 and over bypasses the step. It fades, and the chain's latency does not change. */
#define TONEWIRE_CHAIN_BYPASS(step) TONEWIRE_CHAIN_PARAM(step, 255)

/*
 * A chain of the `count` built-in effects in `types`, with `param_count` parameters set
 * (`param_values[i]` at index `param_indices[i]`) before it is first heard. NULL for a type
 * that is not built in, a count outside 1 .. TONEWIRE_CHAIN_MAX_STEPS, or no memory.
 * Destroy it with tonewire_effect_destroy.
 */
tonewire_effect *tonewire_chain_create(const int *types, int count, const int *param_indices,
                                       const float *param_values, int param_count, double sample_rate);

#ifdef __cplusplus
}
#endif

#endif
