// SPDX-License-Identifier: MIT
#ifndef TONEWIRE_PLUGINS_H
#define TONEWIRE_PLUGINS_H

/*
 * What the engine needs from plugin hosting, and nothing more.
 *
 * Hosting CLAP and VST3 plugins, in process or in a child, is a desktop thing: a phone has
 * no plugins to load. So the engine reaches all of it through this header, and a build
 * links one of two files behind it - tonewire_plugins.c, which dispatches to the CLAP,
 * VST3 and bridge hosts, or tonewire_plugins_none.c, where nothing can be loaded and every
 * call says so.
 */

#include "tonewire_effects.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The out-of-process host's path, or ""/NULL to host plugins in this process. */
void tonewire_plugins_set_host(const char *path);

/* A plugin as an insert or as an instrument, or NULL. Control thread: loads libraries. */
tonewire_effect *tonewire_plugins_create(const char *plugin_id, int as_instrument,
                                         double sample_rate, uint32_t max_frames);

/* Whether an instrument plugin takes notes; one that does not would sit silent. */
int tonewire_plugins_accepts_notes(tonewire_effect *effect);

/* One packed MIDI message (see tonewire_engine.h) to a plugin playing a channel. Audio thread. */
void tonewire_plugins_send_midi(tonewire_effect *instrument, int32_t message);

/* Release what a channel's instrument plugin is holding. Audio thread. */
void tonewire_plugins_all_notes_off(tonewire_effect *instrument, int channel);

int tonewire_plugins_editor_available(tonewire_effect *effect);
int tonewire_plugins_editor_open(tonewire_effect *effect, const char *title);
void tonewire_plugins_editor_close(tonewire_effect *effect);

#ifdef __cplusplus
}
#endif

#endif
