// SPDX-License-Identifier: MIT
#ifndef TONEWIRE_SFIZZ_H
#define TONEWIRE_SFIZZ_H

/* An SFZ instrument on a channel, played by a libsfizz opened at run time; see tonewire_sfizz.c. */

#include "tonewire_effects.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Whether `id` names an SFZ instrument: "sfz:<libsfizz>|<file.sfz>[|cc=value,...]". */
int tonewire_sfizz_is_id(const char *id);

/* Loads the instrument, or NULL. Control thread: opens the library and reads the samples. */
tonewire_effect *tonewire_sfizz_create(const char *id, double sample_rate, uint32_t max_frames);

/* One packed engine message (tonewire_engine.h). Audio thread. */
void tonewire_sfizz_send_midi(tonewire_effect *instrument, int32_t message);

/* Releases every held note. Audio thread. */
void tonewire_sfizz_all_notes_off(tonewire_effect *instrument);

#ifdef __cplusplus
}
#endif

#endif
