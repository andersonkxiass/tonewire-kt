// SPDX-License-Identifier: MIT
/*
 * Plugin hosting on the desktop: the CLAP and VST3 hosts in this process, and the bridge
 * to a child process that runs either of them in isolation.
 *
 * Moved out of the engine unchanged, so the engine itself builds where there are no
 * plugins at all. See tonewire_plugins.h.
 */

#include "tonewire_sfizz.h"
#include "tonewire_nam.h"
#include "tonewire_plugins.h"
#include "tonewire_bridge.h"
#include "tonewire_clap.h"
#include "tonewire_vst3.h"

#include <stdio.h>
#include <string.h>

/* Packed MIDI types; see tonewire_engine.h. */
enum {
    NOTE_OFF = 0,
    NOTE_ON = 1,
    CONTROL_CHANGE = 2,
    PITCH_BEND = 3,
    ALL_NOTES_OFF = 4
};

/*
 * Where to find the child that hosts plugins out of process, or "" to host them here.
 *
 * Isolation is opt-in rather than the default because it costs a plugin its editor: the
 * window would belong to a process with no user interface. That is a real trade, so it is
 * the user's to make.
 */
static char g_plugin_host[1024];

void tonewire_plugins_set_host(const char *path) {
    if (!path) {
        g_plugin_host[0] = '\0';
        return;
    }
    strncpy(g_plugin_host, path, sizeof(g_plugin_host) - 1);
    g_plugin_host[sizeof(g_plugin_host) - 1] = '\0';
}

/*
 * Plugin ids carry their format.
 *
 * CLAP ids are reverse-DNS strings the plugin chose; VST3 ids are a class UID in hex,
 * which says nothing about itself. Prefixing only the VST3 ones keeps every document
 * saved before VST3 existed readable, and makes the format obvious wherever an id turns
 * up - in a save file, in a log, in a menu.
 */
#define TONEWIRE_VST3_PREFIX "vst3:"

static const char *vst3_id_of(const char *plugin_id) {
    const size_t len = strlen(TONEWIRE_VST3_PREFIX);
    if (strncmp(plugin_id, TONEWIRE_VST3_PREFIX, len) == 0) return plugin_id + len;
    return NULL;
}

/* Build a plugin the way the user asked for it: in its own process, or in this one. */
tonewire_effect *tonewire_plugins_create(const char *plugin_id, int as_instrument,
                                         double sample_rate, uint32_t max_frames) {
    /* Not a plugin at all, so never bridged: an SFZ file played in this process. */
    if (tonewire_sfizz_is_id(plugin_id))
        return as_instrument ? tonewire_sfizz_create(plugin_id, sample_rate, max_frames) : NULL;
    /* An amp capture or a cabinet response: an effect, also in this process. */
    if (tonewire_nam_is_id(plugin_id))
        return as_instrument ? NULL : tonewire_nam_effect_create(plugin_id, sample_rate, max_frames);
    if (g_plugin_host[0]) {
        tonewire_effect *bridged = tonewire_bridge_create(g_plugin_host,
                                                          tonewire_clap_get_search_path(),
                                                          plugin_id, as_instrument,
                                                          sample_rate, max_frames);
        if (bridged) return bridged;
        fprintf(stderr, "[bridge] falling back to in-process hosting for %s\n", plugin_id);
    }
    const char *vst3 = vst3_id_of(plugin_id);
    if (vst3) return tonewire_vst3_create(vst3, as_instrument, sample_rate, max_frames);

    return as_instrument ? tonewire_clap_create_instrument(plugin_id, sample_rate, max_frames)
                         : tonewire_clap_create(plugin_id, sample_rate, max_frames);
}

/* A bridged plugin was already checked when it was chosen from the menu; asking again
 * would mean a round trip for a question the descriptor answered. */
int tonewire_plugins_accepts_notes(tonewire_effect *effect) {
    if (!effect) return 0;
    if (effect->type == TONEWIRE_EFFECT_VST3) return tonewire_vst3_accepts_notes(effect);
    return effect->type != TONEWIRE_EFFECT_CLAP || tonewire_clap_accepts_notes(effect);
}

void tonewire_plugins_send_midi(tonewire_effect *instrument, int32_t msg) {
    const int type = (msg >> 24) & 0xFF;
    const int chan = (msg >> 16) & 0xFF;
    const int d1 = (msg >> 8) & 0xFF;
    const int d2 = msg & 0xFF;

    /* A plugin in another process takes the message as it is packed and unpacks it over
     * there; one hosted here is called directly. Everything else about them is identical,
     * which is what the shared vtable is for. */
    if (instrument->type == TONEWIRE_EFFECT_SFZ) {
        tonewire_sfizz_send_midi(instrument, msg);
        return;
    }

    if (instrument->type == TONEWIRE_EFFECT_BRIDGE) {
        tonewire_bridge_queue_midi(instrument, msg);
        return;
    }

    if (instrument->type == TONEWIRE_EFFECT_VST3) {
        switch (type) {
            case NOTE_ON: tonewire_vst3_note_on(instrument, chan, d1, d2); return;
            case NOTE_OFF: tonewire_vst3_note_off(instrument, chan, d1); return;
            case PITCH_BEND: tonewire_vst3_pitch_bend(instrument, d1 | (d2 << 7)); return;
            default: return;
        }
    }

    switch (type) {
        case NOTE_ON:
            tonewire_clap_note_on(instrument, chan, d1, d2);
            return;
        case NOTE_OFF:
            tonewire_clap_note_off(instrument, chan, d1);
            return;
        case ALL_NOTES_OFF:
            tonewire_clap_all_notes_off(instrument, chan);
            return;
        case PITCH_BEND:
            tonewire_clap_pitch_bend(instrument, chan, d1 | (d2 << 7));
            return;
        case CONTROL_CHANGE:
            /* Includes the RPN that sets the bend range, so this is not optional if the
             * written bends are to arrive at the right depth. */
            tonewire_clap_control_change(instrument, chan, d1, d2);
            return;
        default:
            return;
    }
}

void tonewire_plugins_all_notes_off(tonewire_effect *instrument, int channel) {
    if (instrument->type == TONEWIRE_EFFECT_SFZ) {
        tonewire_sfizz_all_notes_off(instrument);
        return;
    }
    tonewire_clap_all_notes_off(instrument, channel);
}

/*
 * Editors, for whichever kind of plugin is in hand. The dispatch lives here because this
 * is where the effect types are known; everything above sees one question - does this
 * thing have an editor, and please open it.
 */
int tonewire_plugins_editor_available(tonewire_effect *fx) {
    if (!fx) return 0;
    if (fx->type == TONEWIRE_EFFECT_VST3) return tonewire_vst3_gui_available(fx);
    if (fx->type == TONEWIRE_EFFECT_CLAP) return tonewire_clap_gui_available(fx);
    if (fx->type == TONEWIRE_EFFECT_BRIDGE) return tonewire_bridge_editor_available(fx);
    return 0;
}

int tonewire_plugins_editor_open(tonewire_effect *fx, const char *title) {
    if (!fx) return -1;
    if (fx->type == TONEWIRE_EFFECT_VST3) return tonewire_vst3_gui_open(fx, title);
    if (fx->type == TONEWIRE_EFFECT_CLAP) return tonewire_clap_gui_open(fx, title);
    if (fx->type == TONEWIRE_EFFECT_BRIDGE) return tonewire_bridge_editor_open(fx, title);
    return -1;
}

void tonewire_plugins_editor_close(tonewire_effect *fx) {
    if (!fx) return;
    if (fx->type == TONEWIRE_EFFECT_VST3) tonewire_vst3_gui_close(fx);
    else if (fx->type == TONEWIRE_EFFECT_CLAP) tonewire_clap_gui_close(fx);
    else if (fx->type == TONEWIRE_EFFECT_BRIDGE) tonewire_bridge_editor_close(fx);
}
