// SPDX-License-Identifier: MIT
/*
 * tonewire_clap — hosting CLAP plugins as inserts.
 *
 * CLAP first, and probably CLAP only for a while, because it is by a wide margin the
 * least hostile format to host: plain C structs and function pointers, no COM, no
 * refcounting, no RDF, no bundle format to parse — and, uniquely, a threading contract
 * documented per function rather than passed down as folklore. It is MIT, so nothing
 * here constrains what licence this project eventually picks.
 *
 * A hosted plugin is exposed as a `tonewire_effect`: the same vtable the built-in reverb
 * and delay implement. That was the point of building the insert slots that way — the
 * mixer does not learn a second mechanism, it just gets another kind of insert.
 *
 * ## What this is and is not
 * The plugin runs **in-process**. That is the deliberate first step: a crashing plugin
 * takes the app with it, which is why every serious host eventually moves plugins into
 * their own process. The cost argument against sandboxing (Ardour's, about context
 * switches per buffer) does not bind a score player at 512-frame blocks, so the process
 * split is a later change rather than a design constraint — the command surface here is
 * already narrow enough to put a pipe behind.
 *
 * Not yet: out-of-process isolation.
 */
#ifndef TONEWIRE_CLAP_H
#define TONEWIRE_CLAP_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#include "tonewire_effects.h"

/* Opaque scan result: the plugins found on this machine. */
typedef struct tonewire_clap_scan tonewire_clap_scan;

/*
 * An additional directory to search, beyond the standard CLAP locations — a
 * user-configured plugin folder, and what tests point at a fixture with. NULL or ""
 * clears it. Applies to both scanning and instantiation, so a plugin can always be
 * created from the same places it was found.
 */
void tonewire_clap_set_search_path(const char *path);

/*
 * Search the standard CLAP locations and the extra path, and return what was found.
 * Never NULL — a machine with no plugins yields an empty scan.
 */
tonewire_clap_scan *tonewire_clap_scan_create(void);

/* The extra search path, as last set. Handed to a child process so it looks where we do. */
const char *tonewire_clap_get_search_path(void);

uint32_t tonewire_clap_scan_count(tonewire_clap_scan *scan);

/* Stable identifier used to instantiate, e.g. "com.example.gain". NULL if out of range. */
const char *tonewire_clap_scan_id(tonewire_clap_scan *scan, uint32_t index);

/* Human-readable name, e.g. "Gain". NULL if out of range. */
const char *tonewire_clap_scan_name(tonewire_clap_scan *scan, uint32_t index);

/* Vendor, or "" when the plugin did not say. NULL if out of range. */
const char *tonewire_clap_scan_vendor(tonewire_clap_scan *scan, uint32_t index);

/*
 * 1 if the plugin declares itself an instrument, from its descriptor's feature list.
 *
 * Read here rather than by asking each plugin, which would mean instantiating every one
 * on the machine just to fill in a menu.
 */
int tonewire_clap_scan_is_instrument(tonewire_clap_scan *scan, uint32_t index);

void tonewire_clap_scan_destroy(tonewire_clap_scan *scan);

/*
 * Instantiate `plugin_id` and wrap it as an insert, or NULL if it could not be found,
 * created, initialised or activated. Destroying the returned effect deactivates and
 * destroys the plugin and releases its library.
 */
tonewire_effect *tonewire_clap_create(const char *plugin_id, double sample_rate, uint32_t max_frames);

/*
 * The same, but as an *instrument*: it is given no audio input and generates into the
 * output instead, and notes are routed to it rather than to the synth. A plugin only
 * makes sense this way if it accepts notes — see [tonewire_clap_accepts_notes].
 */
tonewire_effect *tonewire_clap_create_instrument(const char *plugin_id,
                                             double sample_rate,
                                             uint32_t max_frames);

/* 1 if the plugin has a note input, i.e. can serve as an instrument. */
int tonewire_clap_accepts_notes(tonewire_effect *effect);

/*
 * A plugin's own settings as an opaque blob. Save returns bytes written, 0 if there is
 * nothing to save, or a negative number whose magnitude is the size needed when
 * `capacity` was too small. Load returns 0 on success.
 */
int tonewire_clap_state_save(tonewire_effect *effect, unsigned char *out, uint32_t capacity);
int tonewire_clap_state_load(tonewire_effect *effect, const unsigned char *data, uint32_t size);

/* Queue notes for the plugin's next block. See the implementation on timing. */
void tonewire_clap_note_on(tonewire_effect *effect, int channel, int key, int velocity);
void tonewire_clap_note_off(tonewire_effect *effect, int channel, int key);
void tonewire_clap_all_notes_off(tonewire_effect *effect, int channel);

/* Pitch bend as a 14-bit value, 8192 at rest. Delivered in whichever dialect the plugin
 * accepts — raw MIDI, or a CLAP tuning expression in semitones. */
void tonewire_clap_pitch_bend(tonewire_effect *effect, int channel, int value);

/* A controller. Only reaches plugins that speak MIDI; CLAP has no generic equivalent. */
void tonewire_clap_control_change(tonewire_effect *effect, int channel, int controller, int value);

/* Number of parameters the hosted plugin exposes; 0 if this is not a plugin insert. */
uint32_t tonewire_clap_param_count(tonewire_effect *effect);

/*
 * Describe a parameter. `name` must have room for at least 64 bytes. Returns 0 on
 * success. The id returned is the plugin's own stable parameter id, which is what
 * tonewire_effect_set_param expects — not the index.
 */
int tonewire_clap_param_info(tonewire_effect *effect,
                           uint32_t index,
                           uint32_t *out_id,
                           char *name,
                           double *out_min,
                           double *out_max,
                           double *out_default);

/* Current value of a parameter by its plugin id. Returns 0 on success. */
int tonewire_clap_param_value(tonewire_effect *effect, uint32_t param_id, double *out_value);

/*
 * 1 if this plugin offers an editor this host can actually show, 0 otherwise.
 *
 * "Actually show" means it supports the Cocoa window API in either floating or embedded
 * mode. A plugin with no GUI at all, or one offering only an API we cannot provide, is
 * reported as having none rather than being opened into a blank window.
 */
int tonewire_clap_gui_available(tonewire_effect *effect);

/*
 * Open the plugin's editor. Returns 0 on success.
 *
 * Floating is preferred wherever the plugin supports it — the plugin owns its window,
 * no handle crosses the boundary, and the host does no window management at all. Only
 * when the plugin insists on being embedded does the host create a window of its own to
 * parent it into.
 *
 * Safe to call when the editor is already open; it is brought to the front instead.
 */
int tonewire_clap_gui_open(tonewire_effect *effect, const char *title);

/* Close the editor if it is open. Idempotent. */
void tonewire_clap_gui_close(tonewire_effect *effect);

/* 1 while the editor is open. */
int tonewire_clap_gui_is_open(tonewire_effect *effect);

#ifdef __cplusplus
}
#endif

#endif /* TONEWIRE_CLAP_H */
