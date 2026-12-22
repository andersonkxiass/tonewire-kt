// SPDX-License-Identifier: MIT
/*
 * A stand-in for FluidSynth, built only to test the playback engine against.
 *
 * The engine takes a synth handle and the addresses of five FluidSynth functions, so
 * anything exporting those names under the same signatures can be driven by it. This one
 * makes no sound worth hearing: while a channel has a note held it writes a constant level
 * (velocity / 127 * 0.5) into that channel's stereo pair. A constant makes the tests
 * exact - the sample an event landed on, a fader, a pan law, a mute - where a waveform
 * would need tolerances.
 *
 * It mixes into the buffers rather than overwriting them, as FluidSynth does.
 *
 * Build: native/build-test-synth-macos.sh (the result is committed).
 */
#include <stdlib.h>
#include <string.h>

#define CHANNELS 32
#define KEYS 128

typedef struct {
    unsigned char velocity[CHANNELS][KEYS];
    int controls[CHANNELS];
    int bend[CHANNELS];
    int all_notes_off[CHANNELS];
} test_synth;

void *test_synth_create(void) {
    test_synth *s = (test_synth *)calloc(1, sizeof(test_synth));
    if (s) for (int c = 0; c < CHANNELS; c++) s->bend[c] = 8192;
    return s;
}

void test_synth_destroy(void *synth) { free(synth); }

static int valid(int chan) { return chan >= 0 && chan < CHANNELS; }

static float level_of(const test_synth *s, int chan) {
    int loudest = 0;
    for (int k = 0; k < KEYS; k++) {
        if (s->velocity[chan][k] > loudest) loudest = s->velocity[chan][k];
    }
    return (float)loudest / 127.0f * 0.5f;
}

/* Bookkeeping the tests read back. */
int test_synth_controls(void *synth, int chan) { return valid(chan) ? ((test_synth *)synth)->controls[chan] : -1; }
int test_synth_bend(void *synth, int chan) { return valid(chan) ? ((test_synth *)synth)->bend[chan] : -1; }
int test_synth_all_notes_off(void *synth, int chan) { return valid(chan) ? ((test_synth *)synth)->all_notes_off[chan] : -1; }

int fluid_synth_process(void *synth, int len, int nfx, float *fx[], int nout, float *out[]) {
    (void)nfx;
    (void)fx;
    test_synth *s = (test_synth *)synth;
    for (int pair = 0; pair * 2 + 1 < nout && pair < CHANNELS; pair++) {
        const float level = level_of(s, pair);
        if (level == 0.0f) continue;
        for (int i = 0; i < len; i++) {
            out[pair * 2][i] += level;
            out[pair * 2 + 1][i] += level;
        }
    }
    return 0;
}

int fluid_synth_noteon(void *synth, int chan, int key, int vel) {
    if (!valid(chan) || key < 0 || key >= KEYS) return -1;
    ((test_synth *)synth)->velocity[chan][key] = (unsigned char)vel;
    return 0;
}

int fluid_synth_noteoff(void *synth, int chan, int key) {
    if (!valid(chan) || key < 0 || key >= KEYS) return -1;
    ((test_synth *)synth)->velocity[chan][key] = 0;
    return 0;
}

int fluid_synth_cc(void *synth, int chan, int ctrl, int val) {
    (void)ctrl;
    (void)val;
    if (!valid(chan)) return -1;
    ((test_synth *)synth)->controls[chan]++;
    return 0;
}

int fluid_synth_pitch_bend(void *synth, int chan, int val) {
    if (!valid(chan)) return -1;
    ((test_synth *)synth)->bend[chan] = val;
    return 0;
}

int fluid_synth_all_notes_off(void *synth, int chan) {
    test_synth *s = (test_synth *)synth;
    for (int c = 0; c < CHANNELS; c++) {
        if (chan >= 0 && c != chan) continue;
        memset(s->velocity[c], 0, KEYS);
        s->all_notes_off[c]++;
    }
    return 0;
}
