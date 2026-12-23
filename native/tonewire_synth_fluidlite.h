// SPDX-License-Identifier: MIT
#ifndef TONEWIRE_SYNTH_FLUIDLITE_H
#define TONEWIRE_SYNTH_FLUIDLITE_H

/*
 * FluidLite, the SoundFont synth the phones run, as a tonewire_synth.
 *
 * FluidLite is not thread-safe, so once an engine plays it only the audio thread touches
 * it. MIDI arrives through the engine (scheduled, or sent to play now). Loading a bank and
 * changing the room take a lock the audio thread only ever tries: while one is held the
 * engine renders silence and keeps the MIDI that arrives for afterwards.
 *
 * It is one stereo source: everything it plays comes out on strip 0. FluidLite can split
 * its output per channel, but drops its reverb when it does.
 */

#include "tonewire_synth.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tonewire_fluidlite tonewire_fluidlite;

tonewire_fluidlite *tonewire_fluidlite_create(double sample_rate, int polyphony);
/* Only once no engine plays it any more. */
void tonewire_fluidlite_destroy(tonewire_fluidlite *synth);

/* The table to give tonewire_engine_create_with_synth. The synth stays the caller's. */
void tonewire_fluidlite_source(tonewire_fluidlite *synth, tonewire_synth *out);

/*
 * Load a SoundFont on top of what is loaded; FluidLite searches the newest first. When
 * `bank` and `program` are not negative, a program change to that pair selects from this
 * font explicitly, which is how an instrument fetched on its own wins over the core bank.
 * Returns the font id, or -1.
 */
int tonewire_fluidlite_load(tonewire_fluidlite *synth, const char *path, int bank, int program);

void tonewire_fluidlite_set_gain(tonewire_fluidlite *synth, float gain);
void tonewire_fluidlite_set_reverb(tonewire_fluidlite *synth, double room_size, double damping,
                                   double width, double level);
void tonewire_fluidlite_set_chorus(tonewire_fluidlite *synth, int on);

/* Voices sounding at the last block. */
int tonewire_fluidlite_active_voices(tonewire_fluidlite *synth);

/* MIDI the audio thread had to drop because a load held the synth for too long. */
int tonewire_fluidlite_dropped(tonewire_fluidlite *synth);

#ifdef __cplusplus
}
#endif

#endif
