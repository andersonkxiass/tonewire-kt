// SPDX-License-Identifier: MIT
/*
 * FluidLite as a tonewire_synth; see tonewire_synth_fluidlite.h.
 *
 * Every call into FluidLite happens under `lock`. The audio thread only ever tries it:
 * when a load holds it, the block is silence and the MIDI the engine hands over meanwhile
 * waits in `pending`, which belongs to the audio thread alone. The engine applies MIDI
 * between the slices it renders, so a message parked there is played at the top of the
 * very next slice - the same sample it was meant for.
 */

#include "tonewire_synth_fluidlite.h"
#include "tonewire_lock.h"

#include <fluidlite.h>

#include <stdatomic.h>
#include <stdlib.h>

#define PENDING_CAPACITY 1024
#define MAX_PINNED 256

enum { NOTE_OFF, NOTE_ON, CONTROL_CHANGE, PITCH_BEND, ALL_NOTES_OFF, PROGRAM_CHANGE };

typedef struct {
    int bank;
    int program;
    int font;
} pinned_font;

struct tonewire_fluidlite {
    fluid_settings_t *settings;
    fluid_synth_t *synth;
    tonewire_lock lock;

    /* Audio thread only. */
    struct { int type, channel, a, b; } pending[PENDING_CAPACITY];
    int pending_count;

    /* (bank, program) pairs that select from one font explicitly. Under `lock`. */
    pinned_font pinned[MAX_PINNED];
    int pinned_count;

    _Atomic int voices;
    _Atomic int dropped;
};

/* Park a message for the next render. Audio thread. */
static void park(tonewire_fluidlite *s, int type, int channel, int a, int b) {
    if (s->pending_count >= PENDING_CAPACITY) {
        atomic_fetch_add_explicit(&s->dropped, 1, memory_order_relaxed);
        return;
    }
    s->pending[s->pending_count].type = type;
    s->pending[s->pending_count].channel = channel;
    s->pending[s->pending_count].a = a;
    s->pending[s->pending_count].b = b;
    s->pending_count++;
}

static void select_program(tonewire_fluidlite *s, int channel, int bank, int program) {
    for (int i = 0; i < s->pinned_count; i++) {
        if (s->pinned[i].bank == bank && s->pinned[i].program == program) {
            fluid_synth_program_select(s->synth, channel, (unsigned)s->pinned[i].font,
                                       (unsigned)bank, (unsigned)program);
            return;
        }
    }
    /* Bank first: on channel 10 the bank is what makes the program a drum kit. */
    fluid_synth_bank_select(s->synth, channel, (unsigned)bank);
    fluid_synth_program_change(s->synth, channel, program);
}

/* Apply what is parked. Audio thread, holding `lock`. */
static void apply_pending(tonewire_fluidlite *s) {
    for (int i = 0; i < s->pending_count; i++) {
        const int ch = s->pending[i].channel, a = s->pending[i].a, b = s->pending[i].b;
        switch (s->pending[i].type) {
            case NOTE_ON: fluid_synth_noteon(s->synth, ch, a, b); break;
            case NOTE_OFF: fluid_synth_noteoff(s->synth, ch, a); break;
            case CONTROL_CHANGE: fluid_synth_cc(s->synth, ch, a, b); break;
            case PITCH_BEND: fluid_synth_pitch_bend(s->synth, ch, a); break;
            case ALL_NOTES_OFF: fluid_synth_cc(s->synth, ch, 123, 0); break;
            case PROGRAM_CHANGE: select_program(s, ch, a, b); break;
            default: break;
        }
    }
    s->pending_count = 0;
}

static int process(void *context, int frames, int nfx, float **fx, int nout, float **out) {
    (void)nfx;
    (void)fx;
    tonewire_fluidlite *s = (tonewire_fluidlite *)context;
    if (nout < 2) return 0;
    if (!tonewire_lock_try(&s->lock)) return 0; /* a load holds it: silence, MIDI kept */
    apply_pending(s);
    /* Overwrites rather than mixes, which is right: the engine cleared the strip, and
     * nothing else writes to it. Reverb is mixed in here, by FluidLite. */
    fluid_synth_write_float(s->synth, frames, out[0], 0, 1, out[1], 0, 1);
    atomic_store_explicit(&s->voices, fluid_synth_get_active_voice_count(s->synth),
                          memory_order_relaxed);
    tonewire_lock_release(&s->lock);
    return 0;
}

static void note_on(void *c, int channel, int key, int velocity) {
    park((tonewire_fluidlite *)c, velocity > 0 ? NOTE_ON : NOTE_OFF, channel, key, velocity);
}
static void note_off(void *c, int channel, int key) { park((tonewire_fluidlite *)c, NOTE_OFF, channel, key, 0); }
static void control_change(void *c, int channel, int controller, int value) {
    park((tonewire_fluidlite *)c, CONTROL_CHANGE, channel, controller, value);
}
static void pitch_bend(void *c, int channel, int value) { park((tonewire_fluidlite *)c, PITCH_BEND, channel, value, 0); }
static void all_notes_off(void *c, int channel) { park((tonewire_fluidlite *)c, ALL_NOTES_OFF, channel, 0, 0); }
static void program_change(void *c, int channel, int bank, int program) {
    park((tonewire_fluidlite *)c, PROGRAM_CHANGE, channel, bank, program);
}

tonewire_fluidlite *tonewire_fluidlite_create(double sample_rate, int polyphony) {
    tonewire_fluidlite *s = (tonewire_fluidlite *)calloc(1, sizeof(tonewire_fluidlite));
    if (!s) return NULL;
    s->settings = new_fluid_settings();
    if (!s->settings) {
        free(s);
        return NULL;
    }
    fluid_settings_setnum(s->settings, "synth.sample-rate", sample_rate);
    fluid_settings_setint(s->settings, "synth.polyphony", polyphony > 0 ? polyphony : 128);
    s->synth = new_fluid_synth(s->settings);
    if (!s->synth) {
        delete_fluid_settings(s->settings);
        free(s);
        return NULL;
    }
    tonewire_lock_init(&s->lock);
    atomic_store(&s->voices, 0);
    atomic_store(&s->dropped, 0);
    return s;
}

void tonewire_fluidlite_destroy(tonewire_fluidlite *s) {
    if (!s) return;
    delete_fluid_synth(s->synth);
    delete_fluid_settings(s->settings);
    tonewire_lock_destroy(&s->lock);
    free(s);
}

void tonewire_fluidlite_source(tonewire_fluidlite *s, tonewire_synth *out) {
    if (!s || !out) return;
    out->context = s;
    out->process = process;
    out->note_on = note_on;
    out->note_off = note_off;
    out->control_change = control_change;
    out->pitch_bend = pitch_bend;
    out->all_notes_off = all_notes_off;
    out->program_change = program_change;
    out->release = NULL;
}

int tonewire_fluidlite_load(tonewire_fluidlite *s, const char *path, int bank, int program) {
    if (!s || !path) return -1;
    tonewire_lock_acquire(&s->lock);
    const int font = fluid_synth_sfload(s->synth, path, 1);
    if (font >= 0 && bank >= 0 && program >= 0 && s->pinned_count < MAX_PINNED) {
        s->pinned[s->pinned_count].bank = bank;
        s->pinned[s->pinned_count].program = program;
        s->pinned[s->pinned_count].font = font;
        s->pinned_count++;
    }
    tonewire_lock_release(&s->lock);
    return font;
}

void tonewire_fluidlite_set_gain(tonewire_fluidlite *s, float gain) {
    if (!s) return;
    tonewire_lock_acquire(&s->lock);
    fluid_synth_set_gain(s->synth, gain);
    tonewire_lock_release(&s->lock);
}

void tonewire_fluidlite_set_reverb(tonewire_fluidlite *s, double room_size, double damping,
                                   double width, double level) {
    if (!s) return;
    tonewire_lock_acquire(&s->lock);
    fluid_synth_set_reverb(s->synth, room_size, damping, width, level);
    tonewire_lock_release(&s->lock);
}

void tonewire_fluidlite_set_chorus(tonewire_fluidlite *s, int on) {
    if (!s) return;
    tonewire_lock_acquire(&s->lock);
    fluid_synth_set_chorus_on(s->synth, on ? 1 : 0);
    tonewire_lock_release(&s->lock);
}

int tonewire_fluidlite_active_voices(tonewire_fluidlite *s) {
    return s ? atomic_load_explicit(&s->voices, memory_order_relaxed) : 0;
}

int tonewire_fluidlite_dropped(tonewire_fluidlite *s) {
    return s ? atomic_load_explicit(&s->dropped, memory_order_relaxed) : 0;
}
