// SPDX-License-Identifier: MIT
/*
 * Plugin hosting where there is none: a build for a platform with no plugins to load.
 * Every slot still takes the built-in effects, which are the engine's own.
 */

#include "tonewire_plugins.h"

#include <stddef.h>

void tonewire_plugins_set_host(const char *path) { (void)path; }

tonewire_effect *tonewire_plugins_create(const char *plugin_id, int as_instrument,
                                         double sample_rate, uint32_t max_frames) {
    (void)plugin_id;
    (void)as_instrument;
    (void)sample_rate;
    (void)max_frames;
    return NULL;
}

int tonewire_plugins_accepts_notes(tonewire_effect *effect) { (void)effect; return 0; }
void tonewire_plugins_send_midi(tonewire_effect *instrument, int32_t message) { (void)instrument; (void)message; }
void tonewire_plugins_all_notes_off(tonewire_effect *instrument, int channel) { (void)instrument; (void)channel; }
int tonewire_plugins_editor_available(tonewire_effect *effect) { (void)effect; return 0; }
int tonewire_plugins_editor_open(tonewire_effect *effect, const char *title) { (void)effect; (void)title; return -1; }
void tonewire_plugins_editor_close(tonewire_effect *effect) { (void)effect; }
