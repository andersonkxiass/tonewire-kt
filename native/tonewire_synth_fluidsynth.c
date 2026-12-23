// SPDX-License-Identifier: MIT
/*
 * FluidSynth as a tonewire_synth.
 *
 * Bound by address, not linked: the caller hands over the synth handle and the functions
 * it came with, so the engine cannot break when the FluidSynth beside it is rebuilt, and
 * does not care whether that copy was bundled, installed, or built for a phone.
 */

#include "tonewire_synth.h"

#include <stdlib.h>

typedef int (*fluid_process_fn)(void *synth, int len, int nfx, float *fx[], int nout, float *out[]);
typedef int (*fluid_noteon_fn)(void *synth, int chan, int key, int vel);
typedef int (*fluid_noteoff_fn)(void *synth, int chan, int key);
typedef int (*fluid_cc_fn)(void *synth, int chan, int ctrl, int val);
typedef int (*fluid_bend_fn)(void *synth, int chan, int val);
typedef int (*fluid_allnotesoff_fn)(void *synth, int chan);

typedef struct {
    void *synth;
    fluid_process_fn process;
    fluid_noteon_fn noteon;
    fluid_noteoff_fn noteoff;
    fluid_cc_fn cc;
    fluid_bend_fn bend;
    fluid_allnotesoff_fn all_notes_off;
} fluid_source;

static int fluid_process(void *context, int frames, int nfx, float **fx, int nout, float **out) {
    fluid_source *s = (fluid_source *)context;
    return s->process(s->synth, frames, nfx, fx, nout, out);
}

static void fluid_note_on(void *context, int channel, int key, int velocity) {
    fluid_source *s = (fluid_source *)context;
    if (s->noteon) s->noteon(s->synth, channel, key, velocity);
}

static void fluid_note_off(void *context, int channel, int key) {
    fluid_source *s = (fluid_source *)context;
    if (s->noteoff) s->noteoff(s->synth, channel, key);
}

static void fluid_control_change(void *context, int channel, int controller, int value) {
    fluid_source *s = (fluid_source *)context;
    if (s->cc) s->cc(s->synth, channel, controller, value);
}

static void fluid_pitch_bend(void *context, int channel, int value) {
    fluid_source *s = (fluid_source *)context;
    if (s->bend) s->bend(s->synth, channel, value);
}

static void fluid_all_notes_off(void *context, int channel) {
    fluid_source *s = (fluid_source *)context;
    if (s->all_notes_off) s->all_notes_off(s->synth, channel);
}

int tonewire_synth_fluidsynth(tonewire_synth *out, void *synth, void *process_fn,
                              void *noteon_fn, void *noteoff_fn, void *cc_fn,
                              void *bend_fn, void *all_notes_off_fn) {
    if (!out || !synth || !process_fn) return -1;
    fluid_source *s = (fluid_source *)calloc(1, sizeof(fluid_source));
    if (!s) return -1;
    s->synth = synth;
    s->process = (fluid_process_fn)process_fn;
    s->noteon = (fluid_noteon_fn)noteon_fn;
    s->noteoff = (fluid_noteoff_fn)noteoff_fn;
    s->cc = (fluid_cc_fn)cc_fn;
    s->bend = (fluid_bend_fn)bend_fn;
    s->all_notes_off = (fluid_allnotesoff_fn)all_notes_off_fn;

    out->context = s;
    out->process = fluid_process;
    out->note_on = fluid_note_on;
    out->note_off = fluid_note_off;
    out->control_change = fluid_control_change;
    out->pitch_bend = fluid_pitch_bend;
    out->all_notes_off = fluid_all_notes_off;
    out->release = free;
    return 0;
}
