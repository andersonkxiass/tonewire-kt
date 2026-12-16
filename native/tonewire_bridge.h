// SPDX-License-Identifier: MIT
/*
 * Hosting a plugin in a child process. See tonewire_bridge_protocol.h for the contract.
 *
 * What comes back is an ordinary `tonewire_effect`, so an isolated plugin drops into the
 * same insert slot and the same instrument slot as any other. Isolation is a transport
 * detail; nothing above this line changes because of it.
 */
#ifndef TONEWIRE_BRIDGE_H
#define TONEWIRE_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#include "tonewire_effects.h"

/*
 * Start `plugin_id` under `host_binary` and wrap it as an insert, or NULL if the child
 * would not start or the plugin would not load there.
 */
tonewire_effect *tonewire_bridge_create(const char *host_binary,
                                    const char *search_path,
                                    const char *plugin_id,
                                    int as_instrument,
                                    double sample_rate,
                                    uint32_t max_frames);

/* Queue a packed MIDI message (as ScheduledMidi packs them) for the next block. */
void tonewire_bridge_queue_midi(tonewire_effect *effect, int32_t message);

/*
 * Whether this effect is a plugin running in its own process at all.
 *
 * Ask this first. The health queries below answer 0 for an in-process plugin as well as
 * for a dead one, and those are not the same state: an ordinary plugin is not "dead", it
 * simply has no separate life to report on.
 */
int tonewire_bridge_is_isolated(tonewire_effect *effect);

/* 0 once the child has stopped answering and the channel has been muted. */
int tonewire_bridge_is_alive(tonewire_effect *effect);

/*
 * The editor, which the child owns and shows itself. Opening is asynchronous — the
 * interface thread must not wait on a plugin building a window — so success here means
 * the request was delivered, not that a window is up yet.
 */
int tonewire_bridge_editor_available(tonewire_effect *effect);
int tonewire_bridge_editor_open(tonewire_effect *effect, const char *title);
void tonewire_bridge_editor_close(tonewire_effect *effect);

/* Blocks the child did not deliver on time, whether or not it recovered. */
int64_t tonewire_bridge_late_blocks(tonewire_effect *effect);

/* The child's process id, so a test can kill it and prove the host survives. */
int tonewire_bridge_child_pid(tonewire_effect *effect);

#ifdef __cplusplus
}
#endif

#endif /* TONEWIRE_BRIDGE_H */
