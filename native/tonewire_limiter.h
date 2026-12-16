// SPDX-License-Identifier: MIT
#ifndef TONEWIRE_LIMITER_H
#define TONEWIRE_LIMITER_H

/*
 * A stereo-linked peak limiter for the end of a chain: what lets a volume go up to the
 * level other apps play at without the peaks clipping. No lookahead (that would add
 * latency to live playing): the gain drops on the sample that would cross the ceiling,
 * so the output never exceeds it, and recovers over `release_ms`. Real-time safe: no
 * allocation, no locks; one instance per audio thread.
 */
typedef struct {
    float ceiling;      /* Linear: the most any sample may reach. */
    float release;      /* Per-sample smoothing towards unity. */
    float gain;         /* Current gain, 1 when not limiting. */
    float lowest;       /* Lowest gain since the last read (for a meter). */
} tonewire_limiter;

void tonewire_limiter_init(tonewire_limiter *lim, double sample_rate, float ceiling_db, float release_ms);

/* Limits `left` and `right` in place (`right` may be NULL for mono). */
void tonewire_limiter_process(tonewire_limiter *lim, float *left, float *right, int frames);

/* The deepest gain reduction since the last call, in dB (0 when it did not act), and resets it. */
float tonewire_limiter_take_reduction_db(tonewire_limiter *lim);

#endif
