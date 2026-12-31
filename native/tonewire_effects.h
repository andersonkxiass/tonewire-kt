// SPDX-License-Identifier: MIT
/*
 * tonewire_effects — built-in insert effects, behind one vtable.
 *
 * The vtable is the point. An insert is anything that can process a stereo block, so a
 * hosted CLAP or VST3 plugin will later be another implementation of this same struct
 * rather than a second mechanism bolted alongside — the mixer will not know or care which
 * it is holding.
 *
 * Effects are also usable standalone (create / process / destroy on one thread, no engine
 * involved). That is what lets the JVM fallback path run exactly the same DSP through its
 * Kotlin AudioEffect interface instead of a reimplementation of it, and what lets the DSP
 * be tested off-device with an impulse.
 */
#ifndef TONEWIRE_EFFECTS_H
#define TONEWIRE_EFFECTS_H

#ifdef __cplusplus
extern "C" {
#endif

/* Effect type ids. Mirrored by EffectType in Kotlin — keep the numbers in step. */
enum {
    TONEWIRE_EFFECT_REVERB = 1,
    TONEWIRE_EFFECT_DELAY = 2,
    /* Guitar pedals: what goes in front of an amp. */
    TONEWIRE_EFFECT_GATE = 3,
    TONEWIRE_EFFECT_OVERDRIVE = 4,
    /* A clean jazz amp and its cabinet: speaker rolloff, body, compression, a small box. */
    TONEWIRE_EFFECT_JAZZ_AMP = 5,
    /* Dynamics: a compressor, to round a pick's attack off and even a line out. */
    TONEWIRE_EFFECT_COMPRESSOR = 6,
    /* Frequencies: bass and treble shelves, a sweepable mid, a high cut. */
    TONEWIRE_EFFECT_EQ = 7,
    /* Modulation: a chorus, a short delay swept by a slow wave and mixed back in. */
    TONEWIRE_EFFECT_CHORUS = 8,
    /* A hosted plugin, built by tonewire_clap.c rather than the registry below. It fills
     * in the same vtable, which is the whole reason inserts were shaped this way. */
    TONEWIRE_EFFECT_CLAP = 100,
    /* A plugin living in its own process; see tonewire_bridge.h. Fills the same vtable,
     * so nothing downstream can tell the difference. */
    TONEWIRE_EFFECT_BRIDGE = 101,
    /* A VST3 plugin; see tonewire_vst3.h. Same vtable again. */
    TONEWIRE_EFFECT_VST3 = 102,
    /* A sampled instrument in SFZ, played by sfizz; see tonewire_sfizz.h. */
    TONEWIRE_EFFECT_SFZ = 103,
    /* A Neural Amp Modeler capture (.nam) or a cabinet impulse response (.wav) as an insert;
     * see tonewire_nam.h. Same vtable again. */
    TONEWIRE_EFFECT_NAM = 104
};

/* Parameter indices, per effect type. Mirrored by EffectType.Param in Kotlin. */
enum {
    /* Reverb */
    TONEWIRE_REVERB_MIX = 0,      /* 0 dry .. 1 wet */
    TONEWIRE_REVERB_ROOM_SIZE = 1,/* 0 small .. 1 cavernous */
    TONEWIRE_REVERB_DAMPING = 2,  /* 0 bright .. 1 dark */
    TONEWIRE_REVERB_WIDTH = 3,    /* 0 mono .. 1 wide */

    /* Delay */
    TONEWIRE_DELAY_MIX = 0,       /* 0 dry .. 1 wet */
    TONEWIRE_DELAY_TIME_MS = 1,   /* 1 .. 2000 */
    TONEWIRE_DELAY_FEEDBACK = 2,  /* 0 .. 0.95 */
    TONEWIRE_DELAY_SPREAD = 3,    /* 0 .. 1, right channel offset for ping-pong feel */

    /* Noise gate */
    TONEWIRE_GATE_THRESHOLD_DB = 0, /* -90 .. 0; opens above, closes 6 dB below */
    TONEWIRE_GATE_RELEASE_MS = 1,   /* 5 .. 1000, how long the tail takes to fade */

    /* Overdrive */
    TONEWIRE_DRIVE_GAIN = 0,      /* 0 .. 1, 0 to 45 dB into the clipper */
    TONEWIRE_DRIVE_TONE = 1,      /* 0 dark .. 1 bright */
    TONEWIRE_DRIVE_LEVEL = 2,     /* 0 .. 1, -24 to +6 dB out */

    /* Jazz amp */
    TONEWIRE_AMP_TONE = 0,        /* 0 dark (1.8 kHz) .. 1 open (6 kHz); 0.48 is about 3.2 kHz */
    TONEWIRE_AMP_BODY = 1,        /* 0 .. 1, 0 to +6 dB at 180 Hz */
    TONEWIRE_AMP_ROOM = 2,        /* 0 none .. 0.5 a small cabinet .. 1 a live room */

    /* Compressor */
    TONEWIRE_COMP_THRESHOLD_DB = 0, /* -60 .. 0 */
    TONEWIRE_COMP_RATIO = 1,        /* 1 .. 20 */
    TONEWIRE_COMP_ATTACK_MS = 2,    /* 0.1 .. 100; under 2 ms it takes the pick's click */
    TONEWIRE_COMP_RELEASE_MS = 3,   /* 10 .. 1000 */
    TONEWIRE_COMP_MAKEUP_DB = 4,    /* 0 .. 24 */
    TONEWIRE_COMP_SOFTEN = 5,       /* 0 .. 1: how far the onset of each note is taken down
                                       (a fingertip's attack rather than a pick's) */

    /* EQ */
    TONEWIRE_EQ_BASS_DB = 0,      /* -15 .. 15, a shelf under 150 Hz */
    TONEWIRE_EQ_MID_DB = 1,       /* -15 .. 15, a bell at MID_HZ */
    TONEWIRE_EQ_MID_HZ = 2,       /* 150 .. 6000 */
    TONEWIRE_EQ_TREBLE_DB = 3,    /* -15 .. 15, a shelf over 3 kHz */
    TONEWIRE_EQ_CUT_HZ = 4,       /* 500 .. 20000, a high cut */

    /* Chorus */
    TONEWIRE_CHORUS_RATE_HZ = 0,  /* 0.05 .. 5 */
    TONEWIRE_CHORUS_DEPTH_MS = 1, /* 0 .. 10 */
    TONEWIRE_CHORUS_MIX = 2       /* 0 dry .. 1 even */
};

/* How many parameters an effect type has, so a caller can size a settings array. 0 for a
 * type that is unknown or that is not built in (a hosted plugin asks the plugin). */
int tonewire_effect_param_count(int type);

/*
 * One insert. `state` is the effect's own data; the function pointers are its behaviour.
 * `process` runs on the audio thread and must not allocate, lock or block.
 */
typedef struct tonewire_effect {
    void *state;
    int type;
    void (*process)(void *state, float *left, float *right, int frames);
    void (*set_param)(void *state, int index, float value);
    void (*reset)(void *state);
    void (*destroy)(void *state);

    /*
     * Optional: an effect that can fill more than one stereo pair.
     *
     * A drum instrument offers a bus per drum so each can be mixed on its own. Both are
     * NULL for everything that cannot — the built-in DSP, and anything reached through a
     * process boundary, whose shared block carries exactly one pair. Callers ask
     * [tonewire_effect_output_pairs] rather than testing the pointers.
     *
     * `outs` holds two pointers per pair. Same rules as `process`: audio thread, no
     * allocation, no locks.
     */
    int (*output_pairs)(void *state);
    void (*process_multi)(void *state, float *const *outs, int pairs, int frames);
} tonewire_effect;

/* Create an effect of `type`, or NULL if the type is unknown or allocation failed. */
tonewire_effect *tonewire_effect_create(int type, double sample_rate);

/* Run `frames` samples through `effect` in place. Audio thread. */
void tonewire_effect_process(tonewire_effect *effect, float *left, float *right, int frames);

/* How many stereo output pairs `effect` can fill. 1 unless it says otherwise. */
int tonewire_effect_output_pairs(tonewire_effect *effect);

/*
 * Fill `pairs` stereo destinations. Falls back to the ordinary stereo path for an effect
 * that has only one bus, so callers need not branch. Audio thread.
 */
void tonewire_effect_process_multi(tonewire_effect *effect, float *const *outs, int pairs, int frames);

void tonewire_effect_set_param(tonewire_effect *effect, int index, float value);

/* Drop tail state (delay lines, reverb decay) without changing parameters. */
void tonewire_effect_reset(tonewire_effect *effect);

void tonewire_effect_destroy(tonewire_effect *effect);

#ifdef __cplusplus
}
#endif

#endif /* TONEWIRE_EFFECTS_H */
