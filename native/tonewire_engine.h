// SPDX-License-Identifier: MIT
#ifndef TONEWIRE_ENGINE_H
#define TONEWIRE_ENGINE_H

/*
 * The playback engine: an output device, a synth driven from a sample-accurate event
 * queue, a mixer of strips with inserts (built-in effects, and on the desktop CLAP and
 * VST3 plugins, those run out of process), meters, and offline stem rendering.
 *
 * The synth is the caller's. tonewire_engine_create takes a FluidSynth handle and the
 * addresses of the FluidSynth functions it calls, so the engine neither links nor ships
 * FluidSynth; tonewire_engine_create_with_synth takes any source (tonewire_synth.h).
 * See tonewire_audio.c for the behaviour of each call.
 */

#include "tonewire_synth.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void *tonewire_engine_create(void *synth, void *process_fn, void *noteon_fn, void *noteoff_fn, void *cc_fn, void *bend_fn, void *all_notes_off_fn, int strips, int fx_pairs, int capacity, double sample_rate);
void *tonewire_engine_create_with_synth(const tonewire_synth *synth, int strips, int fx_pairs, int capacity, double sample_rate);
int tonewire_engine_schedule(void *handle, const int64_t *times, const int32_t *messages, int count);
int tonewire_engine_send(void *handle, const int32_t *messages, int count);
void tonewire_engine_clear_events(void *handle);
int tonewire_engine_insert_slots(void);
int tonewire_engine_render_offline(void *handle, int frames, float **stems, float *master_l, float *master_r, float *fx_l, float *fx_r);
int tonewire_engine_strip_count(void *handle);
int tonewire_engine_bus_strip(void *handle, int channel, int bus);
int tonewire_engine_bus_count(void *handle, int channel);
void tonewire_engine_set_plugin_host(const char *path);
int tonewire_engine_set_insert(void *handle, int chain, int slot, int type);
int tonewire_engine_set_insert_chain(void *handle, int chain, int slot, const int *types, int count, const int *param_indices, const float *param_values, int param_count);
int tonewire_engine_set_insert_plugin(void *handle, int chain, int slot, const char *plugin_id);
int tonewire_engine_set_insert_param(void *handle, int chain, int slot, int param, float value);
int tonewire_engine_set_instrument(void *handle, int chain, const char *plugin_id);
int tonewire_engine_all_notes_off(void *handle, int chain);
void *tonewire_engine_instrument(void *handle, int chain);
int tonewire_engine_editor_available(void *effect);
int tonewire_engine_editor_open(void *effect, const char *title);
void tonewire_engine_editor_close(void *effect);
void *tonewire_engine_insert_effect(void *handle, int chain, int slot);
int64_t tonewire_engine_sample_position(void *handle);
int64_t tonewire_engine_late_events(void *handle);
int tonewire_engine_start(void *handle);
void tonewire_engine_stop(void *handle);
void tonewire_engine_destroy(void *handle);
void tonewire_engine_set_gain(void *handle, int strip, float value);
void tonewire_engine_set_pan(void *handle, int strip, float value);
void tonewire_engine_set_muted(void *handle, int strip, int value);
void tonewire_engine_set_soloed(void *handle, int strip, int value);
void tonewire_engine_set_master_gain(void *handle, float value);
float tonewire_engine_get_master_gain(void *handle);
float tonewire_engine_peak(void *handle, int strip);
float tonewire_engine_master_peak(void *handle);
void tonewire_engine_clear_meters(void *handle);
double tonewire_engine_latency_ms(void *handle);
int tonewire_engine_xruns(void *handle);
/* Times the output was lost while running and opened again (see tonewire_device.h). */
int tonewire_engine_output_recoveries(void *handle);
/* How the output keeps up: see tonewire_device_late_blocks and _peak_load. */
int64_t tonewire_engine_output_late_blocks(void *handle);
int tonewire_engine_output_peak_load(void *handle, int reset);
/* Tests only: stage an output that dies under a running stream. */
void tonewire_engine_test_stall_output(void *handle);

#ifdef __cplusplus
}
#endif

#endif
