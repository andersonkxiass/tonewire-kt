// SPDX-License-Identifier: MIT
/*
 * An SFZ instrument, played by sfizz, standing in for the synth on one channel.
 *
 * Why: a SoundFont preset has one sample per key and velocity zone, and replays it
 * identically every time. A sampled instrument in SFZ carries what makes a player sound
 * like one - round robins, so a repeated chord is never the same recording twice, release
 * noises, and controllers for pickup and tone - and sfizz is the BSD-licensed player for it.
 *
 * Bound by address, as FluidSynth is: libsfizz is opened by path, never linked, so a build
 * without it still runs and the channel simply stays on the synth.
 *
 * The plugin id is   sfz:<libsfizz path>|<.sfz path>[|<cc>=<value>,<cc>=<value>...]
 * The list holds the instrument's own settings, applied once after loading: `vol=-4`
 * trims the instrument's output by 4 dB, to sit with the soundbank's band, and `100=0` sets
 * CC 100 to 0 (an archtop's pickup blend, say). An item `20>100` instead renames CC 20 to
 * 100 for good, so the caller can turn a control whose own number the score uses for
 * something else.
 */

#include "tonewire_sfizz.h"

#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *(*create_fn)(void);
typedef void (*free_fn)(void *);
typedef int (*load_fn)(void *, const char *); /* bool, widened by the C ABI */
typedef void (*set_int_fn)(void *, int);
typedef void (*set_float_fn)(void *, float);
typedef void (*set_uint_fn)(void *, unsigned int);
typedef void (*note_fn)(void *, int delay, int note, int velocity);
typedef void (*cc_fn)(void *, int delay, int cc, int value);
typedef void (*bend_fn)(void *, int delay, int pitch);
typedef void (*render_fn)(void *, float **channels, int count, int frames);
typedef void (*silence_fn)(void *);

typedef struct {
    void *lib;
    void *synth;
    free_fn release;
    note_fn note_on;
    note_fn note_off;
    cc_fn cc;
    bend_fn bend;
    render_fn render;
    silence_fn all_sound_off;
    /* Controllers renamed on the way in: remap[n] is what sfizz hears for CC n, or -1 to
     * keep n. Lets a caller reach a control the bookkeeping filter would drop. */
    signed char remap[128];
    float trim; /* linear, on the rendered block */
} sfz_state;

static void sfz_process(void *state, float *left, float *right, int frames) {
    sfz_state *s = (sfz_state *)state;
    float *channels[2] = {left, right};
    s->render(s->synth, channels, 2, frames);
    if (s->trim != 1.0f) {
        for (int i = 0; i < frames; i++) {
            left[i] *= s->trim;
            right[i] *= s->trim;
        }
    }
}

static void sfz_set_param(void *state, int index, float value) {
    (void)state; (void)index; (void)value;
}

static void sfz_reset(void *state) {
    sfz_state *s = (sfz_state *)state;
    s->all_sound_off(s->synth);
}

static void sfz_destroy(void *state) {
    sfz_state *s = (sfz_state *)state;
    if (!s) return;
    if (s->synth) s->release(s->synth);
    if (s->lib) dlclose(s->lib);
    free(s);
}

#define BIND(field, type, name)                                    \
    do {                                                           \
        s->field = (type)dlsym(s->lib, name);                      \
        if (!s->field) { fprintf(stderr, "[sfz] %s missing\n", name); goto fail; } \
    } while (0)

tonewire_effect *tonewire_sfizz_create(const char *id, double sample_rate, uint32_t max_frames) {
    if (!tonewire_sfizz_is_id(id)) return NULL;

    /* Split a copy of the id: library, file, controllers. */
    char spec[4096];
    snprintf(spec, sizeof spec, "%s", id + 4);
    char *file = strchr(spec, '|');
    if (!file) return NULL;
    *file++ = '\0';
    char *ccs = strchr(file, '|');
    if (ccs) *ccs++ = '\0';

    sfz_state *s = (sfz_state *)calloc(1, sizeof(sfz_state));
    if (!s) return NULL;
    memset(s->remap, -1, sizeof s->remap);
    s->trim = 1.0f;
    tonewire_effect *fx = NULL;

    s->lib = dlopen(spec, RTLD_NOW | RTLD_LOCAL);
    if (!s->lib) {
        fprintf(stderr, "[sfz] cannot open %s: %s\n", spec, dlerror());
        goto fail;
    }
    create_fn create;
    load_fn load;
    set_int_fn set_block;
    set_float_fn set_rate;
    set_uint_fn set_preload;
    create = (create_fn)dlsym(s->lib, "sfizz_create_synth");
    load = (load_fn)dlsym(s->lib, "sfizz_load_file");
    set_block = (set_int_fn)dlsym(s->lib, "sfizz_set_samples_per_block");
    set_rate = (set_float_fn)dlsym(s->lib, "sfizz_set_sample_rate");
    set_preload = (set_uint_fn)dlsym(s->lib, "sfizz_set_preload_size");
    if (!create || !load || !set_block || !set_rate) {
        fprintf(stderr, "[sfz] %s is not a sfizz library\n", spec);
        goto fail;
    }
    BIND(release, free_fn, "sfizz_free");
    BIND(note_on, note_fn, "sfizz_send_note_on");
    BIND(note_off, note_fn, "sfizz_send_note_off");
    BIND(cc, cc_fn, "sfizz_send_cc");
    BIND(bend, bend_fn, "sfizz_send_pitch_wheel");
    BIND(render, render_fn, "sfizz_render_block");
    BIND(all_sound_off, silence_fn, "sfizz_all_sound_off");

    s->synth = create();
    if (!s->synth) goto fail;
    set_block(s->synth, (int)max_frames);
    set_rate(s->synth, (float)sample_rate);
    /* A generous head of every sample in memory, the rest streamed from disk. */
    if (set_preload) set_preload(s->synth, 32768);
    if (!load(s->synth, file)) {
        fprintf(stderr, "[sfz] cannot load %s\n", file);
        goto fail;
    }

    for (char *item = ccs ? strtok(ccs, ",") : NULL; item; item = strtok(NULL, ",")) {
        int number, value;
        float db;
        if (sscanf(item, "vol=%f", &db) == 1) {
            s->trim = powf(10.0f, db / 20.0f);
            continue;
        }
        if (sscanf(item, "%d>%d", &number, &value) == 2 &&
            number >= 0 && number < 128 && value >= 0 && value < 128) {
            s->remap[number] = (signed char)value;
            continue;
        }
        if (sscanf(item, "%d=%d", &number, &value) == 2 &&
            number >= 0 && number < 128 && value >= 0 && value < 128)
            s->cc(s->synth, 0, number, value);
    }

    fx = (tonewire_effect *)calloc(1, sizeof(tonewire_effect));
    if (!fx) goto fail;
    fx->state = s;
    fx->type = TONEWIRE_EFFECT_SFZ;
    fx->process = sfz_process;
    fx->set_param = sfz_set_param;
    fx->reset = sfz_reset;
    fx->destroy = sfz_destroy;
    return fx;

fail:
    sfz_destroy(s);
    return NULL;
}

int tonewire_sfizz_is_id(const char *id) {
    return id && strncmp(id, "sfz:", 4) == 0;
}

/*
 * Controllers the score's MIDI uses for its own bookkeeping, which an SFZ instrument may
 * have taken for sound: the app sets the bend range with RPN 0 (CC 101/100, then 6/38),
 * and an archtop library reads CC 100 and 101 as pickup blend and tone. Passing them on
 * would turn the guitar's tone knob every time the score starts. 121 (reset all
 * controllers) would undo the instrument's settings the same way.
 */
static int is_bookkeeping(int cc) {
    return cc == 6 || cc == 38 || (cc >= 98 && cc <= 101) || cc == 121;
}

void tonewire_sfizz_send_midi(tonewire_effect *fx, int32_t message) {
    sfz_state *s = (sfz_state *)fx->state;
    const int type = (message >> 24) & 0xFF;
    const int d1 = (message >> 8) & 0xFF;
    const int d2 = message & 0xFF;
    /* The engine's packed types (tonewire_engine.h): off, on, cc, bend, all off. */
    switch (type) {
        case 1:
            if (d2 > 0) s->note_on(s->synth, 0, d1, d2);
            else s->note_off(s->synth, 0, d1, 0);
            return;
        case 0:
            s->note_off(s->synth, 0, d1, 0);
            return;
        case 2:
            if (d1 == 120 || d1 == 123) { tonewire_sfizz_all_notes_off(fx); return; }
            if (s->remap[d1] >= 0) s->cc(s->synth, 0, s->remap[d1], d2);
            else if (!is_bookkeeping(d1)) s->cc(s->synth, 0, d1, d2);
            return;
        case 3:
            s->bend(s->synth, 0, (d1 | (d2 << 7)) - 8192);
            return;
        case 4:
            tonewire_sfizz_all_notes_off(fx);
            return;
        default:
            return;
    }
}

void tonewire_sfizz_all_notes_off(tonewire_effect *fx) {
    sfz_state *s = (sfz_state *)fx->state;
    /* Notes released, not cut: a stopped transport should still sound like hands
     * leaving the strings. */
    for (int key = 0; key < 128; key++) s->note_off(s->synth, 0, key, 0);
}
