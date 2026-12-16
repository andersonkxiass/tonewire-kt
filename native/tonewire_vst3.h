// SPDX-License-Identifier: MIT
/*
 * Hosting VST3 plugins. See tonewire_vst3.cpp for what this involves and what it does not
 * cover yet.
 *
 * The same shape as the CLAP host, and for the same reason: what comes back is a
 * `tonewire_effect`, so a VST3 plugin drops into the same insert and instrument slots as
 * anything else.
 */
#ifndef TONEWIRE_VST3_H
#define TONEWIRE_VST3_H

#include <stdint.h>

#include "tonewire_effects.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tonewire_vst3_scan tonewire_vst3_scan;

/* An extra directory to search, beyond the standard VST3 locations. */
void tonewire_vst3_set_search_path(const char *path);

tonewire_vst3_scan *tonewire_vst3_scan_create(void);
uint32_t tonewire_vst3_scan_count(tonewire_vst3_scan *scan);

/*
 * The plugin's class UID as hex. Unlike CLAP's reverse-DNS ids this is not readable, but
 * it is what VST3 identifies a plugin by and what a saved document must record.
 */
const char *tonewire_vst3_scan_id(tonewire_vst3_scan *scan, uint32_t index);
const char *tonewire_vst3_scan_name(tonewire_vst3_scan *scan, uint32_t index);
const char *tonewire_vst3_scan_vendor(tonewire_vst3_scan *scan, uint32_t index);

/* 1 when the plugin's subcategories declare it an instrument. */
int tonewire_vst3_scan_is_instrument(tonewire_vst3_scan *scan, uint32_t index);

void tonewire_vst3_scan_destroy(tonewire_vst3_scan *scan);

/* Instantiate and wrap as an insert, or NULL if it would not load. */
tonewire_effect *tonewire_vst3_create(const char *plugin_id,
                                  int as_instrument,
                                  double sample_rate,
                                  uint32_t max_frames);

/* 1 if the plugin has an event input, i.e. can serve as an instrument. */
int tonewire_vst3_accepts_notes(tonewire_effect *effect);

void tonewire_vst3_note_on(tonewire_effect *effect, int channel, int key, int velocity);
void tonewire_vst3_note_off(tonewire_effect *effect, int channel, int key);

/* Bend as a 14-bit wheel value. VST3 carries it as per-note tuning, so this applies to
 * notes started afterwards — see the implementation. */
void tonewire_vst3_pitch_bend(tonewire_effect *effect, int value);

/*
 * The editor. VST3 views are always embedded — the plugin hands back a view and the host
 * supplies the window — so unlike CLAP there is no floating mode to prefer.
 */
int tonewire_vst3_gui_available(tonewire_effect *effect);
int tonewire_vst3_gui_open(tonewire_effect *effect, const char *title);
void tonewire_vst3_gui_close(tonewire_effect *effect);
int tonewire_vst3_gui_is_open(tonewire_effect *effect);

#ifdef __cplusplus
}
#endif

#endif /* TONEWIRE_VST3_H */
