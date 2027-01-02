// SPDX-License-Identifier: MIT
/*
 * Built-in insert effects. See tonewire_effects.h for the contract.
 *
 * Reverb and delay, for music playback: a room to put it in, and an echo. Then the two a
 * guitar wants in front of an amp: a noise gate and an overdrive. All are classic
 * topologies written out here rather than taken from a library, so nothing is vendored
 * and no licence question arises.
 *
 * This file depends on nothing but libc, libm and tonewire_limiter.c, on purpose: the same
 * DSP is compiled into the engine and into standalone CLAP plugins (see plugins/).
 */

#include "tonewire_effects.h"
#include "tonewire_limiter.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Strict C11 has no M_PI (it is POSIX), and the engine builds as strict C11 everywhere. */
#define TONEWIRE_PI 3.14159265358979323846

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
/* Noise gate — a peak follower with hysteresis and a hold, so a note  */
/* that dips near the threshold does not chatter open and shut.        */
/* ------------------------------------------------------------------ */

/* The gain opens this fast: fast enough to keep a pick attack, slow enough not to click. */
#define GATE_ATTACK_MS 0.5
/* How long the level must stay under the close threshold before the gate starts closing. */
#define GATE_HOLD_MS 30.0
/* The peak follower's own fall, independent of the release the player sets. */
#define GATE_ENVELOPE_MS 15.0
/* Closes this far below where it opens. */
#define GATE_HYSTERESIS 0.5f

static float time_coef(double ms, double sample_rate) {
    /* One-pole smoothing coefficient reaching ~63% of a step in `ms`. */
    if (ms <= 0.0) return 1.0f;
    return (float)(1.0 - exp(-1000.0 / (ms * sample_rate)));
}

typedef struct {
    double sample_rate;
    float threshold;   /* linear, where it opens */
    float envelope;
    float envelope_fall;
    float gain;
    float attack;
    float release;
    int hold_samples;
    int hold;
    int open;
} gate_state;

static void gate_process(void *state, float *left, float *right, int frames) {
    gate_state *g = (gate_state *)state;
    const float open_at = g->threshold;
    const float close_at = g->threshold * GATE_HYSTERESIS;
    for (int i = 0; i < frames; i++) {
        const float x = fmaxf(fabsf(left[i]), fabsf(right[i]));
        g->envelope = x > g->envelope ? x : g->envelope * g->envelope_fall;
        if (g->envelope >= open_at) {
            g->open = 1;
            g->hold = g->hold_samples;
        } else if (g->envelope < close_at) {
            if (g->hold > 0) g->hold--;
            else g->open = 0;
        }
        const float target = g->open ? 1.0f : 0.0f;
        g->gain += (target - g->gain) * (g->open ? g->attack : g->release);
        left[i] *= g->gain;
        right[i] *= g->gain;
    }
}

static void gate_set_param(void *state, int index, float value) {
    gate_state *g = (gate_state *)state;
    switch (index) {
        case TONEWIRE_GATE_THRESHOLD_DB:
            g->threshold = powf(10.0f, clampf(value, -90.0f, 0.0f) / 20.0f);
            break;
        case TONEWIRE_GATE_RELEASE_MS:
            g->release = time_coef(clampf(value, 5.0f, 1000.0f), g->sample_rate);
            break;
        default:
            break;
    }
}

static void gate_reset(void *state) {
    gate_state *g = (gate_state *)state;
    g->envelope = 0.0f;
    g->gain = 0.0f;
    g->hold = 0;
    g->open = 0;
}

static void gate_destroy(void *state) { free(state); }

static gate_state *gate_create(double sample_rate) {
    gate_state *g = (gate_state *)calloc(1, sizeof(gate_state));
    if (!g) return NULL;
    g->sample_rate = sample_rate;
    g->attack = time_coef(GATE_ATTACK_MS, sample_rate);
    g->envelope_fall = 1.0f - time_coef(GATE_ENVELOPE_MS, sample_rate);
    g->hold_samples = (int)(GATE_HOLD_MS * sample_rate / 1000.0);
    gate_set_param(g, TONEWIRE_GATE_THRESHOLD_DB, -60.0f);
    gate_set_param(g, TONEWIRE_GATE_RELEASE_MS, 80.0f);
    return g;
}

/* ------------------------------------------------------------------ */
/* Overdrive — gain into an asymmetric soft clipper, run at four times */
/* the rate so the harmonics it makes above Nyquist are filtered out   */
/* instead of folding back as inharmonic fizz, then a tone control.    */
/* ------------------------------------------------------------------ */

#define DRIVE_OVERSAMPLE 4
#define DRIVE_MAX_GAIN_DB 45.0f
/* Below this the drive path is cut, as a Tube Screamer-style pedal does: the low end
 * stays tight instead of turning to mud when it clips. */
#define DRIVE_TIGHT_HZ 160.0
/* Offsets the clipper's curve so the two half-waves clip differently: even harmonics,
 * the "warm" part of a diode or tube clipping. */
#define DRIVE_BIAS 0.2f

typedef struct {
    float b0, b1, b2, a1, a2;
} biquad;

typedef struct {
    float z1, z2;
} biquad_mem;

/* RBJ cookbook lowpass. */
static biquad biquad_lowpass(double cutoff, double sample_rate, double q) {
    const double w0 = 2.0 * TONEWIRE_PI * cutoff / sample_rate;
    const double cw = cos(w0);
    const double alpha = sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    biquad f;
    f.b0 = (float)((1.0 - cw) * 0.5 / a0);
    f.b1 = (float)((1.0 - cw) / a0);
    f.b2 = f.b0;
    f.a1 = (float)(-2.0 * cw / a0);
    f.a2 = (float)((1.0 - alpha) / a0);
    return f;
}

static inline float biquad_run(const biquad *f, biquad_mem *m, float x) {
    /* Transposed direct form II: two state values, good behaviour in float. */
    const float y = f->b0 * x + m->z1;
    m->z1 = f->b1 * x - f->a1 * y + m->z2;
    m->z2 = f->b2 * x - f->a2 * y;
    return y;
}

typedef struct {
    float tight_x, tight_y;   /* one-pole highpass in front of the clipper */
    biquad_mem up[2];         /* interpolation filter, 4th order */
    biquad_mem down[2];       /* decimation filter, 4th order */
    float tone;               /* one-pole lowpass after */
    float dc_x, dc_y;         /* the bias leaves a DC offset; this removes it */
} drive_channel;

typedef struct {
    double sample_rate;
    biquad aa[2];             /* the anti-aliasing pair, shared by up and down */
    float tight_coef;
    float tone_coef;
    float gain, gain_target;  /* linear, smoothed: a knob turned while playing must not crackle */
    float level, level_target;
    float smooth;
    drive_channel ch[2];
} drive_state;

static inline float clip(float x) {
    return tanhf(x + DRIVE_BIAS) - tanhf(DRIVE_BIAS);
}

static float drive_channel_run(drive_state *d, drive_channel *c, float x, float gain) {
    /* Highpass: y[n] = a (y[n-1] + x[n] - x[n-1]). */
    const float hp = d->tight_coef * (c->tight_y + x - c->tight_x);
    c->tight_x = x;
    c->tight_y = hp;
    const float driven = hp * gain;

    /* Zero-stuff to 4x (scaled to keep the level), filter, clip, filter, keep one in four. */
    float out = 0.0f;
    for (int k = 0; k < DRIVE_OVERSAMPLE; k++) {
        float s = k == 0 ? driven * DRIVE_OVERSAMPLE : 0.0f;
        s = biquad_run(&d->aa[0], &c->up[0], s);
        s = biquad_run(&d->aa[1], &c->up[1], s);
        s = clip(s);
        s = biquad_run(&d->aa[0], &c->down[0], s);
        s = biquad_run(&d->aa[1], &c->down[1], s);
        if (k == 0) out = s;
    }

    const float dc = out - c->dc_x + 0.995f * c->dc_y;
    c->dc_x = out;
    c->dc_y = dc;
    c->tone += d->tone_coef * (dc - c->tone);
    return c->tone;
}

static void drive_process(void *state, float *left, float *right, int frames) {
    drive_state *d = (drive_state *)state;
    for (int i = 0; i < frames; i++) {
        d->gain += (d->gain_target - d->gain) * d->smooth;
        d->level += (d->level_target - d->level) * d->smooth;
        left[i] = drive_channel_run(d, &d->ch[0], left[i], d->gain) * d->level;
        right[i] = drive_channel_run(d, &d->ch[1], right[i], d->gain) * d->level;
    }
}

static void drive_set_param(void *state, int index, float value) {
    drive_state *d = (drive_state *)state;
    const float v = clampf(value, 0.0f, 1.0f);
    switch (index) {
        case TONEWIRE_DRIVE_GAIN:
            /* At least 6 dB, so the lowest setting still breaks up when played hard. */
            d->gain_target = powf(10.0f, (6.0f + v * (DRIVE_MAX_GAIN_DB - 6.0f)) / 20.0f);
            break;
        case TONEWIRE_DRIVE_TONE: {
            /* A log sweep, 700 Hz to 12 kHz: equal knob travel, equal change heard. */
            const double cutoff = 700.0 * pow(12000.0 / 700.0, v);
            d->tone_coef = (float)(1.0 - exp(-2.0 * TONEWIRE_PI * cutoff / d->sample_rate));
            break;
        }
        case TONEWIRE_DRIVE_LEVEL:
            d->level_target = powf(10.0f, (-24.0f + v * 30.0f) / 20.0f);
            break;
        default:
            break;
    }
}

static void drive_reset(void *state) {
    drive_state *d = (drive_state *)state;
    memset(d->ch, 0, sizeof d->ch);
    d->gain = d->gain_target;
    d->level = d->level_target;
}

static void drive_destroy(void *state) { free(state); }

static drive_state *drive_create(double sample_rate) {
    drive_state *d = (drive_state *)calloc(1, sizeof(drive_state));
    if (!d) return NULL;
    d->sample_rate = sample_rate;
    /* A 4th-order Butterworth as two biquads (Q from the pole angles), cutting at 0.45 of
     * the original rate: flat through the audible band, steep before Nyquist. */
    const double os_rate = sample_rate * DRIVE_OVERSAMPLE;
    d->aa[0] = biquad_lowpass(0.45 * sample_rate, os_rate, 0.5411961);
    d->aa[1] = biquad_lowpass(0.45 * sample_rate, os_rate, 1.3065630);
    d->tight_coef = (float)(1.0 / (1.0 + 2.0 * TONEWIRE_PI * DRIVE_TIGHT_HZ / sample_rate));
    d->smooth = time_coef(10.0, sample_rate);
    drive_set_param(d, TONEWIRE_DRIVE_GAIN, 0.5f);
    drive_set_param(d, TONEWIRE_DRIVE_TONE, 0.5f);
    drive_set_param(d, TONEWIRE_DRIVE_LEVEL, 0.5f);
    drive_reset(d);
    return d;
}

/* ------------------------------------------------------------------ */
/* Jazz amp - what a clean archtop amp does to a neck pickup: the     */
/* speaker rolls the top off, the cabinet adds low body and takes a   */
/* little bite out of the upper mids, the amp squeezes the peaks, and */
/* the box and the room give two short reflections. Mono, as an amp.  */
/* ------------------------------------------------------------------ */

#define AMP_BODY_HZ 180.0
#define AMP_BITE_HZ 2500.0
#define AMP_BITE_DB -3.0
#define AMP_THRESHOLD 0.1f   /* -20 dBFS */
#define AMP_RATIO 3.0f
#define AMP_MAKEUP 1.0f      /* unity: the amp shapes the part, the fader sets its level */
#define AMP_TAP_A_MS 28.0
#define AMP_TAP_B_MS 47.0

/* RBJ cookbook peaking EQ. */
static biquad biquad_peak(double freq, double sample_rate, double q, double gain_db) {
    const double a = pow(10.0, gain_db / 40.0);
    const double w0 = 2.0 * TONEWIRE_PI * freq / sample_rate;
    const double cw = cos(w0);
    const double alpha = sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha / a;
    biquad f;
    f.b0 = (float)((1.0 + alpha * a) / a0);
    f.b1 = (float)(-2.0 * cw / a0);
    f.b2 = (float)((1.0 - alpha * a) / a0);
    f.a1 = f.b1;
    f.a2 = (float)((1.0 - alpha / a) / a0);
    return f;
}

typedef struct {
    double sample_rate;
    biquad speaker, body, bite;
    biquad_mem speaker_m, body_m, bite_m;
    float env, attack, release;
    float room;
    float *line;
    int length, pos, tap_a, tap_b;
} amp_state;

static void amp_tone(amp_state *a, float v) {
    /* 0 dark (1.8 kHz) .. 1 open (6 kHz), even steps to the ear. */
    const double cutoff = 1800.0 * pow(6000.0 / 1800.0, clampf(v, 0.0f, 1.0f));
    a->speaker = biquad_lowpass(cutoff, a->sample_rate, 0.707);
}

static void amp_body(amp_state *a, float v) {
    a->body = biquad_peak(AMP_BODY_HZ, a->sample_rate, 1.0, 6.0 * clampf(v, 0.0f, 1.0f));
}

static void amp_process(void *state, float *left, float *right, int frames) {
    amp_state *a = (amp_state *)state;
    for (int i = 0; i < frames; i++) {
        float x = 0.5f * (left[i] + right[i]);
        x = biquad_run(&a->speaker, &a->speaker_m, x);
        x = biquad_run(&a->body, &a->body_m, x);
        x = biquad_run(&a->bite, &a->bite_m, x);

        const float level = fabsf(x);
        a->env += (level > a->env ? a->attack : a->release) * (level - a->env);
        float gain = AMP_MAKEUP;
        if (a->env > AMP_THRESHOLD)
            gain *= powf(AMP_THRESHOLD / a->env, 1.0f - 1.0f / AMP_RATIO);
        x *= gain;

        a->line[a->pos] = x;
        int ia = a->pos - a->tap_a; if (ia < 0) ia += a->length;
        int ib = a->pos - a->tap_b; if (ib < 0) ib += a->length;
        const float out = x + a->room * (0.275f * a->line[ia] + 0.175f * a->line[ib]);
        if (++a->pos >= a->length) a->pos = 0;

        left[i] = out;
        right[i] = out;
    }
}

static void amp_set_param(void *state, int index, float value) {
    amp_state *a = (amp_state *)state;
    switch (index) {
        case TONEWIRE_AMP_TONE: amp_tone(a, value); break;
        case TONEWIRE_AMP_BODY: amp_body(a, value); break;
        case TONEWIRE_AMP_ROOM: a->room = 2.0f * clampf(value, 0.0f, 1.0f); break;
        default: break;
    }
}

static void amp_reset(void *state) {
    amp_state *a = (amp_state *)state;
    a->speaker_m = (biquad_mem){0};
    a->body_m = (biquad_mem){0};
    a->bite_m = (biquad_mem){0};
    a->env = 0.0f;
    memset(a->line, 0, (size_t)a->length * sizeof(float));
}

static void amp_destroy(void *state) {
    amp_state *a = (amp_state *)state;
    if (!a) return;
    free(a->line);
    free(a);
}

static amp_state *amp_create(double sample_rate) {
    amp_state *a = (amp_state *)calloc(1, sizeof(amp_state));
    if (!a) return NULL;
    a->sample_rate = sample_rate;
    a->tap_a = (int)(AMP_TAP_A_MS * sample_rate / 1000.0);
    a->tap_b = (int)(AMP_TAP_B_MS * sample_rate / 1000.0);
    a->length = a->tap_b + 1;
    a->line = (float *)calloc((size_t)a->length, sizeof(float));
    if (!a->line) { free(a); return NULL; }
    a->attack = 1.0f - expf(-1.0f / (float)(0.008 * sample_rate));
    a->release = 1.0f - expf(-1.0f / (float)(0.120 * sample_rate));
    a->bite = biquad_peak(AMP_BITE_HZ, sample_rate, 1.0, AMP_BITE_DB);
    amp_tone(a, 0.48f);   /* about 3.2 kHz */
    amp_body(a, 0.5f);    /* +3 dB */
    a->room = 1.0f;
    return a;
}

/* ------------------------------------------------------------------ */
/* Compressor - stereo-linked, peak-sensing, soft at the knee.        */
/* ------------------------------------------------------------------ */

#define COMP_LOOKAHEAD_MS 1.5
typedef struct {
    double sample_rate;
    float threshold, ratio, makeup, attack, release, env;
    /* The transient shaper: a fast and a slow follower; where the fast one runs ahead
     * the note is starting, and that is what is turned down. The audio is delayed by the
     * look-ahead so the gain is already down when the onset arrives. */
    float soften, fast, slow, fast_coef, slow_coef, shaped;
    float *line[2];
    int length, pos;
} comp_state;

static void comp_process(void *state, float *left, float *right, int frames) {
    comp_state *c = (comp_state *)state;
    const float slope = 1.0f - 1.0f / c->ratio;
    for (int i = 0; i < frames; i++) {
        const float level = fmaxf(fabsf(left[i]), fabsf(right[i]));
        c->env += (level > c->env ? c->attack : c->release) * (level - c->env);
        float gain = c->makeup;
        if (c->env > c->threshold) gain *= powf(c->threshold / c->env, slope);
        if (c->soften > 0.0f) {
            c->fast += c->fast_coef * (level - c->fast);
            c->slow += (level > c->slow ? c->slow_coef : c->fast_coef) * (level - c->slow);
            float onset = 1.0f;
            if (c->fast > c->slow && c->fast > 1e-6f) onset = powf(c->slow / c->fast, c->soften);
            /* Held down a little after the onset, let back up smoothly. */
            c->shaped = onset < c->shaped ? onset : c->shaped + c->slow_coef * (onset - c->shaped);
            gain *= c->shaped;
        }
        float l = left[i], r = right[i];
        if (c->length > 0) {
            c->line[0][c->pos] = l; c->line[1][c->pos] = r;
            int at = c->pos + 1; if (at >= c->length) at = 0;
            l = c->line[0][at]; r = c->line[1][at];
            c->pos = at;
        }
        left[i] = l * gain;
        right[i] = r * gain;
    }
}

static void comp_set_param(void *state, int index, float value) {
    comp_state *c = (comp_state *)state;
    switch (index) {
        case TONEWIRE_COMP_THRESHOLD_DB: c->threshold = powf(10.0f, clampf(value, -60.0f, 0.0f) / 20.0f); break;
        case TONEWIRE_COMP_RATIO: c->ratio = clampf(value, 1.0f, 20.0f); break;
        case TONEWIRE_COMP_ATTACK_MS: c->attack = time_coef(clampf(value, 0.1f, 100.0f), c->sample_rate); break;
        case TONEWIRE_COMP_RELEASE_MS: c->release = time_coef(clampf(value, 10.0f, 1000.0f), c->sample_rate); break;
        case TONEWIRE_COMP_MAKEUP_DB: c->makeup = powf(10.0f, clampf(value, 0.0f, 24.0f) / 20.0f); break;
        case TONEWIRE_COMP_SOFTEN: c->soften = clampf(value, 0.0f, 1.0f); break;
        default: break;
    }
}

static void comp_reset(void *state) {
    comp_state *c = (comp_state *)state;
    c->env = c->fast = c->slow = 0.0f;
    c->shaped = 1.0f;
    memset(c->line[0], 0, (size_t)c->length * sizeof(float));
    memset(c->line[1], 0, (size_t)c->length * sizeof(float));
}

static int comp_latency(void *state) { return ((comp_state *)state)->length - 1; }

static void comp_destroy(void *state) {
    comp_state *c = (comp_state *)state;
    if (!c) return;
    free(c->line[0]);
    free(c->line[1]);
    free(c);
}

static comp_state *comp_create(double sample_rate) {
    comp_state *c = (comp_state *)calloc(1, sizeof(comp_state));
    if (!c) return NULL;
    c->sample_rate = sample_rate;
    c->length = (int)(COMP_LOOKAHEAD_MS * sample_rate / 1000.0) + 1;
    c->line[0] = (float *)calloc((size_t)c->length, sizeof(float));
    c->line[1] = (float *)calloc((size_t)c->length, sizeof(float));
    if (!c->line[0] || !c->line[1]) { comp_destroy(c); return NULL; }
    c->fast_coef = time_coef(0.3, sample_rate);
    c->slow_coef = time_coef(25.0, sample_rate);
    c->shaped = 1.0f;
    comp_set_param(c, TONEWIRE_COMP_THRESHOLD_DB, -24.0f);
    comp_set_param(c, TONEWIRE_COMP_RATIO, 4.0f);
    comp_set_param(c, TONEWIRE_COMP_ATTACK_MS, 1.0f);
    comp_set_param(c, TONEWIRE_COMP_RELEASE_MS, 150.0f);
    comp_set_param(c, TONEWIRE_COMP_MAKEUP_DB, 0.0f);
    return c;
}

/* ------------------------------------------------------------------ */
/* EQ - two shelves, a bell, a high cut, a low cut. Stereo.           */
/* ------------------------------------------------------------------ */

/* RBJ cookbook highpass. */
static biquad biquad_highpass(double cutoff, double sample_rate, double q) {
    const double w0 = 2.0 * TONEWIRE_PI * cutoff / sample_rate;
    const double cw = cos(w0);
    const double alpha = sin(w0) / (2.0 * q);
    const double a0 = 1.0 + alpha;
    biquad f;
    f.b0 = (float)((1.0 + cw) * 0.5 / a0);
    f.b1 = (float)(-(1.0 + cw) / a0);
    f.b2 = f.b0;
    f.a1 = (float)(-2.0 * cw / a0);
    f.a2 = (float)((1.0 - alpha) / a0);
    return f;
}

/* RBJ cookbook shelves, slope 1. */
static biquad biquad_shelf(double freq, double sample_rate, double gain_db, int high) {
    const double a = pow(10.0, gain_db / 40.0);
    const double w0 = 2.0 * TONEWIRE_PI * freq / sample_rate;
    const double cw = cos(w0), sw = sin(w0);
    const double alpha = sw / 2.0 * sqrt(2.0);
    const double sa = 2.0 * sqrt(a) * alpha;
    double b0, b1, b2, a0, a1, a2;
    if (high) {
        b0 = a * ((a + 1) + (a - 1) * cw + sa);
        b1 = -2 * a * ((a - 1) + (a + 1) * cw);
        b2 = a * ((a + 1) + (a - 1) * cw - sa);
        a0 = (a + 1) - (a - 1) * cw + sa;
        a1 = 2 * ((a - 1) - (a + 1) * cw);
        a2 = (a + 1) - (a - 1) * cw - sa;
    } else {
        b0 = a * ((a + 1) - (a - 1) * cw + sa);
        b1 = 2 * a * ((a - 1) - (a + 1) * cw);
        b2 = a * ((a + 1) - (a - 1) * cw - sa);
        a0 = (a + 1) + (a - 1) * cw + sa;
        a1 = -2 * ((a - 1) + (a + 1) * cw);
        a2 = (a + 1) + (a - 1) * cw - sa;
    }
    biquad f;
    f.b0 = (float)(b0 / a0); f.b1 = (float)(b1 / a0); f.b2 = (float)(b2 / a0);
    f.a1 = (float)(a1 / a0); f.a2 = (float)(a2 / a0);
    return f;
}

#define EQ_BANDS 5 /* the low cut is the last, and is run only when it is on */
typedef struct {
    double sample_rate;
    float bass_db, mid_db, mid_hz, treble_db, cut_hz, low_cut_hz, treble_hz;
    biquad band[EQ_BANDS];
    biquad_mem mem[2][EQ_BANDS];
} eq_state;

static void eq_design(eq_state *e) {
    e->band[0] = biquad_shelf(150.0, e->sample_rate, e->bass_db, 0);
    e->band[1] = biquad_peak(fmin(e->mid_hz, 0.45 * e->sample_rate), e->sample_rate, 0.9, e->mid_db);
    e->band[2] = biquad_shelf(fmin(e->treble_hz, 0.45 * e->sample_rate), e->sample_rate, e->treble_db, 1);
    e->band[3] = biquad_lowpass(fmin(e->cut_hz, 0.45 * e->sample_rate), e->sample_rate, 0.707);
    if (e->low_cut_hz > 0.0f) e->band[4] = biquad_highpass(e->low_cut_hz, e->sample_rate, 0.707);
}

static void eq_process(void *state, float *left, float *right, int frames) {
    eq_state *e = (eq_state *)state;
    const int bands = e->low_cut_hz > 0.0f ? EQ_BANDS : EQ_BANDS - 1;
    for (int i = 0; i < frames; i++) {
        float l = left[i], r = right[i];
        for (int b = 0; b < bands; b++) {
            l = biquad_run(&e->band[b], &e->mem[0][b], l);
            r = biquad_run(&e->band[b], &e->mem[1][b], r);
        }
        left[i] = l;
        right[i] = r;
    }
}

static void eq_set_param(void *state, int index, float value) {
    eq_state *e = (eq_state *)state;
    switch (index) {
        case TONEWIRE_EQ_BASS_DB: e->bass_db = clampf(value, -15.0f, 15.0f); break;
        case TONEWIRE_EQ_MID_DB: e->mid_db = clampf(value, -15.0f, 15.0f); break;
        case TONEWIRE_EQ_MID_HZ: e->mid_hz = clampf(value, 150.0f, 6000.0f); break;
        case TONEWIRE_EQ_TREBLE_DB: e->treble_db = clampf(value, -15.0f, 15.0f); break;
        case TONEWIRE_EQ_CUT_HZ: e->cut_hz = clampf(value, 500.0f, 20000.0f); break;
        case TONEWIRE_EQ_LOW_CUT_HZ: {
            const int was_on = e->low_cut_hz > 0.0f;
            e->low_cut_hz = value < 20.0f ? 0.0f : clampf(value, 20.0f, 1000.0f);
            /* It starts from rest, not from what it held when it was last on. */
            if (!was_on) e->mem[0][4] = e->mem[1][4] = (biquad_mem){0};
            break;
        }
        case TONEWIRE_EQ_TREBLE_HZ: e->treble_hz = clampf(value, 1000.0f, 16000.0f); break;
        default: return;
    }
    eq_design(e);
}

static void eq_reset(void *state) { memset(((eq_state *)state)->mem, 0, sizeof(((eq_state *)state)->mem)); }
static void eq_destroy(void *state) { free(state); }

static eq_state *eq_create(double sample_rate) {
    eq_state *e = (eq_state *)calloc(1, sizeof(eq_state));
    if (!e) return NULL;
    e->sample_rate = sample_rate;
    e->mid_hz = 800.0f;
    e->cut_hz = 20000.0f;
    e->treble_hz = 3000.0f;
    eq_design(e);
    return e;
}

/* ------------------------------------------------------------------ */
/* Chorus - one swept delay a side, a quarter cycle apart, mixed in.  */
/* ------------------------------------------------------------------ */

#define CHORUS_BASE_MS 12.0
typedef struct {
    double sample_rate;
    float rate, depth, mix, phase;
    float *line[2];
    int length, pos;
} chorus_state;

static float chorus_tap(const float *line, int length, int pos, float delay) {
    float at = (float)pos - delay;
    while (at < 0) at += (float)length;
    const int i = (int)at;
    const float frac = at - (float)i;
    const float a = line[i % length], b = line[(i + 1) % length];
    return a + frac * (b - a);
}

static void chorus_process(void *state, float *left, float *right, int frames) {
    chorus_state *c = (chorus_state *)state;
    const float base = (float)(CHORUS_BASE_MS * c->sample_rate / 1000.0);
    const float swing = (float)(c->depth * c->sample_rate / 1000.0) * 0.5f;
    const float step = (float)(2.0 * TONEWIRE_PI * c->rate / c->sample_rate);
    for (int i = 0; i < frames; i++) {
        c->line[0][c->pos] = left[i];
        c->line[1][c->pos] = right[i];
        const float dl = base + swing * (1.0f + sinf(c->phase));
        const float dr = base + swing * (1.0f + cosf(c->phase));
        const float wl = chorus_tap(c->line[0], c->length, c->pos, dl);
        const float wr = chorus_tap(c->line[1], c->length, c->pos, dr);
        left[i] = left[i] * (1.0f - 0.5f * c->mix) + wl * 0.5f * c->mix;
        right[i] = right[i] * (1.0f - 0.5f * c->mix) + wr * 0.5f * c->mix;
        if (++c->pos >= c->length) c->pos = 0;
        c->phase += step;
        if (c->phase > 2.0f * (float)TONEWIRE_PI) c->phase -= 2.0f * (float)TONEWIRE_PI;
    }
}

static void chorus_set_param(void *state, int index, float value) {
    chorus_state *c = (chorus_state *)state;
    switch (index) {
        case TONEWIRE_CHORUS_RATE_HZ: c->rate = clampf(value, 0.05f, 5.0f); break;
        case TONEWIRE_CHORUS_DEPTH_MS: c->depth = clampf(value, 0.0f, 10.0f); break;
        case TONEWIRE_CHORUS_MIX: c->mix = clampf(value, 0.0f, 1.0f); break;
        default: break;
    }
}

static void chorus_reset(void *state) {
    chorus_state *c = (chorus_state *)state;
    memset(c->line[0], 0, (size_t)c->length * sizeof(float));
    memset(c->line[1], 0, (size_t)c->length * sizeof(float));
}

static void chorus_destroy(void *state) {
    chorus_state *c = (chorus_state *)state;
    if (!c) return;
    free(c->line[0]);
    free(c->line[1]);
    free(c);
}

static chorus_state *chorus_create(double sample_rate) {
    chorus_state *c = (chorus_state *)calloc(1, sizeof(chorus_state));
    if (!c) return NULL;
    c->sample_rate = sample_rate;
    c->length = (int)((CHORUS_BASE_MS + 12.0) * sample_rate / 1000.0) + 4;
    c->line[0] = (float *)calloc((size_t)c->length, sizeof(float));
    c->line[1] = (float *)calloc((size_t)c->length, sizeof(float));
    if (!c->line[0] || !c->line[1]) { chorus_destroy(c); return NULL; }
    c->rate = 0.6f;
    c->depth = 3.0f;
    c->mix = 0.5f;
    return c;
}

/* ------------------------------------------------------------------ */
/* De-esser - a shelf over the sibilant band whose gain follows how   */
/* far that band stands out of the whole signal. Stereo-linked.       */
/* ------------------------------------------------------------------ */

#define DEESS_ATTACK_MS 1.0
#define DEESS_RELEASE_MS 50.0
/* -80 dBFS: under it there is no voice to compare with, only noise. */
#define DEESS_FLOOR 1e-4f

typedef struct {
    double sample_rate;
    float threshold;      /* linear, the top against the whole */
    float floor;          /* linear, the lowest gain the shelf goes to */
    float attack, release;
    float env_all, env_top;
    biquad detector;      /* highpass: what counts as the top */
    biquad_mem detector_m[2];
    /* The shelf is a state variable filter (Simper's), not a biquad: its gain changes every
     * sample, which a biquad's state does not survive. `tan_w` is the only costly part of
     * its design and depends on the frequency alone. At unity gain it passes its input
     * through exactly. */
    float tan_w;
    float ic1[2], ic2[2];
} deess_state;

static inline float follow(float env, float level, float attack, float release) {
    return env + (level > env ? attack : release) * (level - env);
}

static void deess_process(void *state, float *left, float *right, int frames) {
    deess_state *d = (deess_state *)state;
    const float k = 1.41421356f; /* Q 0.707 */
    for (int i = 0; i < frames; i++) {
        const float tl = biquad_run(&d->detector, &d->detector_m[0], left[i]);
        const float tr = biquad_run(&d->detector, &d->detector_m[1], right[i]);
        d->env_all = follow(d->env_all, fmaxf(fabsf(left[i]), fabsf(right[i])), d->attack, d->release);
        d->env_top = follow(d->env_top, fmaxf(fabsf(tl), fabsf(tr)), d->attack, d->release);

        float gain = 1.0f;
        const float allowed = d->threshold * d->env_all;
        if (d->env_top > allowed && d->env_top > DEESS_FLOOR) gain = fmaxf(allowed / d->env_top, d->floor);

        const float a = sqrtf(gain);
        const float g = d->tan_w * sqrtf(a);
        const float a1 = 1.0f / (1.0f + g * (g + k));
        const float a2 = g * a1;
        const float a3 = g * a2;
        const float m0 = gain, m1 = k * (1.0f - a) * a, m2 = 1.0f - gain;
        float *const io[2] = {&left[i], &right[i]};
        for (int ch = 0; ch < 2; ch++) {
            const float v0 = *io[ch];
            const float v3 = v0 - d->ic2[ch];
            const float v1 = a1 * d->ic1[ch] + a2 * v3;
            const float v2 = d->ic2[ch] + a2 * d->ic1[ch] + a3 * v3;
            d->ic1[ch] = 2.0f * v1 - d->ic1[ch];
            d->ic2[ch] = 2.0f * v2 - d->ic2[ch];
            *io[ch] = m0 * v0 + m1 * v1 + m2 * v2;
        }
    }
}

static void deess_set_param(void *state, int index, float value) {
    deess_state *d = (deess_state *)state;
    switch (index) {
        case TONEWIRE_DEESS_FREQ_HZ: {
            const double hz = fmin(clampf(value, 2000.0f, 12000.0f), 0.45 * d->sample_rate);
            d->detector = biquad_highpass(hz, d->sample_rate, 0.707);
            d->tan_w = (float)tan(TONEWIRE_PI * hz / d->sample_rate);
            break;
        }
        case TONEWIRE_DEESS_THRESHOLD_DB:
            d->threshold = powf(10.0f, clampf(value, -40.0f, 0.0f) / 20.0f);
            break;
        case TONEWIRE_DEESS_RANGE_DB:
            d->floor = powf(10.0f, -clampf(value, 0.0f, 24.0f) / 20.0f);
            break;
        default:
            break;
    }
}

static void deess_reset(void *state) {
    deess_state *d = (deess_state *)state;
    d->env_all = d->env_top = 0.0f;
    memset(d->detector_m, 0, sizeof d->detector_m);
    memset(d->ic1, 0, sizeof d->ic1);
    memset(d->ic2, 0, sizeof d->ic2);
}

static void deess_destroy(void *state) { free(state); }

static deess_state *deess_create(double sample_rate) {
    deess_state *d = (deess_state *)calloc(1, sizeof(deess_state));
    if (!d) return NULL;
    d->sample_rate = sample_rate;
    d->attack = time_coef(DEESS_ATTACK_MS, sample_rate);
    d->release = time_coef(DEESS_RELEASE_MS, sample_rate);
    deess_set_param(d, TONEWIRE_DEESS_FREQ_HZ, 5000.0f);
    deess_set_param(d, TONEWIRE_DEESS_THRESHOLD_DB, -12.0f);
    deess_set_param(d, TONEWIRE_DEESS_RANGE_DB, 8.0f);
    return d;
}

/* ------------------------------------------------------------------ */
/* Stereo width - scales the sides against the middle, and can add    */
/* sides of its own: the middle, a little late, added on the left and */
/* taken from the right. What was added cancels when the two are      */
/* summed, so a mono speaker plays what came in.                      */
/* ------------------------------------------------------------------ */

#define WIDTH_DELAY_MS 11.0
/* The low end stays in the middle. */
#define WIDTH_LOW_HZ 250.0

typedef struct {
    float width, width_target;
    float spread, spread_target;
    float smooth;
    biquad low_cut;
    biquad_mem low_cut_m;
    float *line;
    int length, pos;
} width_state;

static void width_process(void *state, float *left, float *right, int frames) {
    width_state *w = (width_state *)state;
    for (int i = 0; i < frames; i++) {
        w->width += (w->width_target - w->width) * w->smooth;
        w->spread += (w->spread_target - w->spread) * w->smooth;
        const float mid = 0.5f * (left[i] + right[i]);
        const float side = 0.5f * (left[i] - right[i]);
        const float late = w->line[w->pos];
        w->line[w->pos] = biquad_run(&w->low_cut, &w->low_cut_m, mid);
        if (++w->pos >= w->length) w->pos = 0;
        const float wide = side * w->width + late * w->spread * 0.7f;
        left[i] = mid + wide;
        right[i] = mid - wide;
    }
}

static void width_set_param(void *state, int index, float value) {
    width_state *w = (width_state *)state;
    switch (index) {
        case TONEWIRE_WIDTH_WIDTH: w->width_target = clampf(value, 0.0f, 2.0f); break;
        case TONEWIRE_WIDTH_SPREAD: w->spread_target = clampf(value, 0.0f, 1.0f); break;
        default: break;
    }
}

static void width_reset(void *state) {
    width_state *w = (width_state *)state;
    w->width = w->width_target;
    w->spread = w->spread_target;
    w->low_cut_m = (biquad_mem){0};
    memset(w->line, 0, (size_t)w->length * sizeof(float));
}

static void width_destroy(void *state) {
    width_state *w = (width_state *)state;
    if (!w) return;
    free(w->line);
    free(w);
}

static width_state *width_create(double sample_rate) {
    width_state *w = (width_state *)calloc(1, sizeof(width_state));
    if (!w) return NULL;
    if (!alloc_line(&w->line, &w->length, (int)(WIDTH_DELAY_MS * sample_rate / 1000.0))) {
        free(w);
        return NULL;
    }
    w->low_cut = biquad_highpass(WIDTH_LOW_HZ, sample_rate, 0.707);
    w->smooth = time_coef(10.0, sample_rate);
    w->width = w->width_target = 1.0f;
    return w;
}

/* ------------------------------------------------------------------ */
/* Limiter - tonewire_limiter.c behind the vtable, with a gain into it */
/* ------------------------------------------------------------------ */

typedef struct {
    double sample_rate;
    float ceiling_db, release_ms;
    float gain, gain_target, smooth;
    tonewire_limiter limiter;
} limit_state;

static void limit_process(void *state, float *left, float *right, int frames) {
    limit_state *l = (limit_state *)state;
    for (int i = 0; i < frames; i++) {
        l->gain += (l->gain_target - l->gain) * l->smooth;
        left[i] *= l->gain;
        right[i] *= l->gain;
    }
    tonewire_limiter_process(&l->limiter, left, right, frames);
}

/* Sets the limiter up again with the gain reduction it had, so nothing jumps. */
static void limit_configure(limit_state *l) {
    const float gain = l->limiter.gain, lowest = l->limiter.lowest;
    tonewire_limiter_init(&l->limiter, l->sample_rate, l->ceiling_db, l->release_ms);
    l->limiter.gain = gain;
    l->limiter.lowest = lowest;
}

static void limit_set_param(void *state, int index, float value) {
    limit_state *l = (limit_state *)state;
    switch (index) {
        case TONEWIRE_LIMITER_GAIN_DB:
            l->gain_target = powf(10.0f, clampf(value, -24.0f, 24.0f) / 20.0f);
            return;
        case TONEWIRE_LIMITER_CEILING_DB: l->ceiling_db = clampf(value, -24.0f, 0.0f); break;
        case TONEWIRE_LIMITER_RELEASE_MS: l->release_ms = clampf(value, 10.0f, 1000.0f); break;
        default: return;
    }
    limit_configure(l);
}

static void limit_reset(void *state) {
    limit_state *l = (limit_state *)state;
    l->gain = l->gain_target;
    l->limiter.gain = l->limiter.lowest = 1.0f;
}

static void limit_destroy(void *state) { free(state); }

static limit_state *limit_create(double sample_rate) {
    limit_state *l = (limit_state *)calloc(1, sizeof(limit_state));
    if (!l) return NULL;
    l->sample_rate = sample_rate;
    l->ceiling_db = -1.0f;
    l->release_ms = 100.0f;
    l->gain_target = 1.0f;
    l->smooth = time_coef(10.0, sample_rate);
    limit_configure(l);
    limit_reset(l);
    return l;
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
        case TONEWIRE_EFFECT_GATE:
            effect->state = gate_create(sample_rate);
            effect->process = gate_process;
            effect->set_param = gate_set_param;
            effect->reset = gate_reset;
            effect->destroy = gate_destroy;
            break;
        case TONEWIRE_EFFECT_OVERDRIVE:
            effect->state = drive_create(sample_rate);
            effect->process = drive_process;
            effect->set_param = drive_set_param;
            effect->reset = drive_reset;
            effect->destroy = drive_destroy;
            break;
        case TONEWIRE_EFFECT_JAZZ_AMP:
            effect->state = amp_create(sample_rate);
            effect->process = amp_process;
            effect->set_param = amp_set_param;
            effect->reset = amp_reset;
            effect->destroy = amp_destroy;
            break;
        case TONEWIRE_EFFECT_COMPRESSOR:
            effect->state = comp_create(sample_rate);
            effect->process = comp_process;
            effect->set_param = comp_set_param;
            effect->reset = comp_reset;
            effect->destroy = comp_destroy;
            effect->latency = comp_latency;
            break;
        case TONEWIRE_EFFECT_EQ:
            effect->state = eq_create(sample_rate);
            effect->process = eq_process;
            effect->set_param = eq_set_param;
            effect->reset = eq_reset;
            effect->destroy = eq_destroy;
            break;
        case TONEWIRE_EFFECT_CHORUS:
            effect->state = chorus_create(sample_rate);
            effect->process = chorus_process;
            effect->set_param = chorus_set_param;
            effect->reset = chorus_reset;
            effect->destroy = chorus_destroy;
            break;
        case TONEWIRE_EFFECT_DEESSER:
            effect->state = deess_create(sample_rate);
            effect->process = deess_process;
            effect->set_param = deess_set_param;
            effect->reset = deess_reset;
            effect->destroy = deess_destroy;
            break;
        case TONEWIRE_EFFECT_WIDTH:
            effect->state = width_create(sample_rate);
            effect->process = width_process;
            effect->set_param = width_set_param;
            effect->reset = width_reset;
            effect->destroy = width_destroy;
            break;
        case TONEWIRE_EFFECT_LIMITER:
            effect->state = limit_create(sample_rate);
            effect->process = limit_process;
            effect->set_param = limit_set_param;
            effect->reset = limit_reset;
            effect->destroy = limit_destroy;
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

int tonewire_effect_param_count(int type) {
    switch (type) {
        case TONEWIRE_EFFECT_REVERB: return 4;
        case TONEWIRE_EFFECT_DELAY: return 4;
        case TONEWIRE_EFFECT_GATE: return 2;
        case TONEWIRE_EFFECT_OVERDRIVE: return 3;
        case TONEWIRE_EFFECT_JAZZ_AMP: return 3;
        case TONEWIRE_EFFECT_COMPRESSOR: return 6;
        case TONEWIRE_EFFECT_EQ: return 7;
        case TONEWIRE_EFFECT_CHORUS: return 3;
        case TONEWIRE_EFFECT_DEESSER: return 3;
        case TONEWIRE_EFFECT_WIDTH: return 2;
        case TONEWIRE_EFFECT_LIMITER: return 3;
        default: return 0;
    }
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

int tonewire_effect_latency(tonewire_effect *effect) {
    return effect && effect->latency ? effect->latency(effect->state) : 0;
}

void tonewire_effect_reset(tonewire_effect *effect) {
    if (effect && effect->reset) effect->reset(effect->state);
}

void tonewire_effect_destroy(tonewire_effect *effect) {
    if (!effect) return;
    if (effect->destroy) effect->destroy(effect->state);
    free(effect);
}
