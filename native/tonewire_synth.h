// SPDX-License-Identifier: MIT
#ifndef TONEWIRE_SYNTH_H
#define TONEWIRE_SYNTH_H

/*
 * The sound source the engine pulls: a synth with one stereo output per MIDI channel.
 *
 * The engine knows nothing about which synth this is. Each platform brings its own -
 * FluidSynth on the desktop, whatever the phones run - and fills in this table. The
 * engine calls it only from the audio thread (and from offline renders, with the device
 * stopped), so an implementation needs no locking of its own against the engine.
 */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tonewire_synth {
    void *context;

    /*
     * Render `frames` samples, MIXING into the buffers (the engine clears them first).
     * `out` holds `nout` planar pointers, left and right of channel 0, then channel 1...;
     * `fx` holds `nfx` likewise for the send returns (reverb, chorus), or is NULL.
     * Returns 0, or non-zero when it could not render, which the engine counts as an xrun.
     */
    int (*process)(void *context, int frames, int nfx, float **fx, int nout, float **out);

    /* MIDI, applied on the audio thread at the sample it was scheduled for. Any may be NULL. */
    void (*note_on)(void *context, int channel, int key, int velocity);
    void (*note_off)(void *context, int channel, int key);
    void (*control_change)(void *context, int channel, int controller, int value);
    void (*pitch_bend)(void *context, int channel, int value); /* 0..16383, 8192 centre */
    void (*all_notes_off)(void *context, int channel);
    /* Bank (0..255, so the GM drum bank 128 fits) then program. NULL where the synth
     * takes program changes some other way. */
    void (*program_change)(void *context, int channel, int bank, int program);

    /* Frees `context` when the engine is destroyed. NULL if the caller owns it. */
    void (*release)(void *context);
} tonewire_synth;

/*
 * A FluidSynth, reached through the addresses of its functions so nothing here links it:
 * fluid_synth_process, _noteon, _noteoff, _cc, _pitch_bend and _all_notes_off. Only
 * `process_fn` is required. The synth itself stays the caller's.
 *
 * Returns 0 and fills `out`, or -1.
 */
int tonewire_synth_fluidsynth(tonewire_synth *out, void *synth, void *process_fn,
                              void *noteon_fn, void *noteoff_fn, void *cc_fn,
                              void *bend_fn, void *all_notes_off_fn);

#ifdef __cplusplus
}
#endif

#endif
