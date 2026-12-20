// SPDX-License-Identifier: MIT
/*
 * Tonewire Pedals: the engine's built-in guitar pedals as CLAP plugins, for any host -
 * Reaper, Bitwig, a DAW through clap-wrapper's VST3/AU, or tonewire's own live chain.
 *
 * The DSP is not here. It is native/tonewire_effects.c, compiled in unchanged: the same
 * code the Guitar Link app runs, so a pedal sounds the same in both. This file is only the
 * CLAP shell around a `tonewire_effect`: descriptors, parameters, state, and a process
 * call that applies parameter changes at the sample they were sent for.
 *
 * Adding a pedal is a table entry: a descriptor, its parameters, and an effect type. See
 * `kinds` below.
 *
 * No editor: hosts show their own controls for a plugin's parameters. Built by
 * build-pedals-clap-macos.sh.
 */

#include <clap/clap.h>

#include "tonewire_effects.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PARAMS 8
/* Bumped when the saved state's layout changes; load refuses what it does not know. */
#define STATE_VERSION 1

/* ---- What each pedal is ---------------------------------------------------------- */

typedef enum { SHOW_PERCENT, SHOW_DB, SHOW_MS } display;

typedef struct {
    /* The CLAP id is the effect's parameter index: hosts save ids in projects, so they
     * must never change once released. */
    clap_id id;
    const char *name;
    double min, max, def;
    display show;
} pedal_param;

typedef struct {
    const clap_plugin_descriptor_t *descriptor;
    int effect_type;
    const pedal_param *params;
    uint32_t param_count;
} pedal_kind;

static const char *const drive_features[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_DISTORTION, CLAP_PLUGIN_FEATURE_STEREO, NULL};
static const char *const gate_features[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_GATE, CLAP_PLUGIN_FEATURE_STEREO, NULL};

static const clap_plugin_descriptor_t drive_descriptor = {
    .clap_version = CLAP_VERSION_INIT,
    .id = "io.github.andersonkxiass.tonewire.drive",
    .name = "Tonewire Drive",
    .vendor = "Tonewire",
    .url = "https://github.com/andersonkxiass/tonewire-kt",
    .manual_url = "",
    .support_url = "",
    .version = "0.1.0",
    .description = "Overdrive: an oversampled asymmetric soft clipper with a tone control.",
    .features = drive_features,
};

static const clap_plugin_descriptor_t gate_descriptor = {
    .clap_version = CLAP_VERSION_INIT,
    .id = "io.github.andersonkxiass.tonewire.gate",
    .name = "Tonewire Gate",
    .vendor = "Tonewire",
    .url = "https://github.com/andersonkxiass/tonewire-kt",
    .manual_url = "",
    .support_url = "",
    .version = "0.1.0",
    .description = "Noise gate with hysteresis and hold, for the hiss of a high-gain amp.",
    .features = gate_features,
};

static const pedal_param drive_params[] = {
    {TONEWIRE_DRIVE_GAIN, "Drive", 0.0, 1.0, 0.5, SHOW_PERCENT},
    {TONEWIRE_DRIVE_TONE, "Tone", 0.0, 1.0, 0.5, SHOW_PERCENT},
    {TONEWIRE_DRIVE_LEVEL, "Level", 0.0, 1.0, 0.5, SHOW_PERCENT},
};

static const pedal_param gate_params[] = {
    {TONEWIRE_GATE_THRESHOLD_DB, "Threshold", -90.0, 0.0, -60.0, SHOW_DB},
    {TONEWIRE_GATE_RELEASE_MS, "Release", 5.0, 1000.0, 80.0, SHOW_MS},
};

static const pedal_kind kinds[] = {
    {&drive_descriptor, TONEWIRE_EFFECT_OVERDRIVE, drive_params, sizeof drive_params / sizeof *drive_params},
    {&gate_descriptor, TONEWIRE_EFFECT_GATE, gate_params, sizeof gate_params / sizeof *gate_params},
};
#define KIND_COUNT (sizeof kinds / sizeof *kinds)

/* ---- One instance ------------------------------------------------------------------ */

typedef struct {
    clap_plugin_t plugin;
    const pedal_kind *kind;
    /* Created on activate, at the host's rate; NULL while inactive. */
    tonewire_effect *effect;
    /* The parameter values. Written by whichever thread receives an event (audio while
     * processing, main otherwise) and read by get_value on main: atomics, not locks. */
    _Atomic double values[MAX_PARAMS];
    /* Set when values changed outside process (state load, a flush while inactive), so
     * the audio thread hands them all to the effect before its next block. */
    _Atomic int dirty;
    /* For a mono bus: the right side the stereo effect is handed and that is discarded. */
    float *scratch;
    uint32_t max_frames;
} pedal;

static pedal *self_of(const clap_plugin_t *plugin) { return (pedal *)plugin->plugin_data; }

static const pedal_param *param_by_id(const pedal *p, clap_id id) {
    for (uint32_t i = 0; i < p->kind->param_count; i++) {
        if (p->kind->params[i].id == id) return &p->kind->params[i];
    }
    return NULL;
}

static double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* Records a value from an event; returns the parameter, or NULL if the id is unknown. */
static const pedal_param *store_value(pedal *p, clap_id id, double value) {
    const pedal_param *param = param_by_id(p, id);
    if (param) atomic_store(&p->values[param->id], clampd(value, param->min, param->max));
    return param;
}

static void push_all(pedal *p) {
    for (uint32_t i = 0; i < p->kind->param_count; i++) {
        const clap_id id = p->kind->params[i].id;
        tonewire_effect_set_param(p->effect, (int)id, (float)atomic_load(&p->values[id]));
    }
}

/* ---- Audio ports: one stereo in, one stereo out ----------------------------------- */

static uint32_t CLAP_ABI ports_count(const clap_plugin_t *plugin, bool is_input) {
    (void)plugin;
    (void)is_input;
    return 1;
}

static bool CLAP_ABI ports_get(const clap_plugin_t *plugin, uint32_t index, bool is_input,
                               clap_audio_port_info_t *info) {
    (void)plugin;
    if (index != 0) return false;
    info->id = 0;
    snprintf(info->name, sizeof info->name, "%s", is_input ? "In" : "Out");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    /* Input and output may share buffers: the effect works in place anyway. */
    info->in_place_pair = 0;
    return true;
}

static const clap_plugin_audio_ports_t audio_ports_ext = {.count = ports_count, .get = ports_get};

/* ---- Parameters --------------------------------------------------------------------- */

static uint32_t CLAP_ABI params_count(const clap_plugin_t *plugin) {
    return self_of(plugin)->kind->param_count;
}

static bool CLAP_ABI params_get_info(const clap_plugin_t *plugin, uint32_t index, clap_param_info_t *info) {
    const pedal *p = self_of(plugin);
    if (index >= p->kind->param_count) return false;
    const pedal_param *param = &p->kind->params[index];
    memset(info, 0, sizeof *info);
    info->id = param->id;
    info->flags = CLAP_PARAM_IS_AUTOMATABLE;
    snprintf(info->name, sizeof info->name, "%s", param->name);
    info->min_value = param->min;
    info->max_value = param->max;
    info->default_value = param->def;
    return true;
}

static bool CLAP_ABI params_get_value(const clap_plugin_t *plugin, clap_id id, double *out) {
    pedal *p = self_of(plugin);
    if (!param_by_id(p, id)) return false;
    *out = atomic_load(&p->values[id]);
    return true;
}

static bool CLAP_ABI params_value_to_text(const clap_plugin_t *plugin, clap_id id, double value, char *out,
                                          uint32_t size) {
    const pedal_param *param = param_by_id(self_of(plugin), id);
    if (!param) return false;
    switch (param->show) {
        case SHOW_PERCENT: snprintf(out, size, "%.0f%%", value * 100.0); break;
        case SHOW_DB: snprintf(out, size, "%.1f dB", value); break;
        case SHOW_MS: snprintf(out, size, "%.0f ms", value); break;
    }
    return true;
}

static bool CLAP_ABI params_text_to_value(const clap_plugin_t *plugin, clap_id id, const char *text,
                                          double *out) {
    const pedal_param *param = param_by_id(self_of(plugin), id);
    if (!param || !text) return false;
    char *end = NULL;
    const double v = strtod(text, &end);
    if (end == text) return false;
    *out = clampd(param->show == SHOW_PERCENT ? v / 100.0 : v, param->min, param->max);
    return true;
}

/* Reads the parameter events in `in`; applies them to the effect only when `apply`. */
static void read_param_events(pedal *p, const clap_input_events_t *in, int apply) {
    const uint32_t count = in->size(in);
    for (uint32_t i = 0; i < count; i++) {
        const clap_event_header_t *h = in->get(in, i);
        if (h->space_id != CLAP_CORE_EVENT_SPACE_ID || h->type != CLAP_EVENT_PARAM_VALUE) continue;
        const clap_event_param_value_t *e = (const clap_event_param_value_t *)h;
        const pedal_param *param = store_value(p, e->param_id, e->value);
        if (param && apply && p->effect) {
            tonewire_effect_set_param(p->effect, (int)param->id, (float)atomic_load(&p->values[param->id]));
        }
    }
}

/* Called while not processing: on the main thread when inactive, or on the audio thread
 * when active but stopped. Either way the next process() pushes the values. */
static void CLAP_ABI params_flush(const clap_plugin_t *plugin, const clap_input_events_t *in,
                                  const clap_output_events_t *out) {
    (void)out;
    pedal *p = self_of(plugin);
    read_param_events(p, in, 0);
    atomic_store(&p->dirty, 1);
}

static const clap_plugin_params_t params_ext = {
    .count = params_count,
    .get_info = params_get_info,
    .get_value = params_get_value,
    .value_to_text = params_value_to_text,
    .text_to_value = params_text_to_value,
    .flush = params_flush,
};

/* ---- State: a version, a count, then the values as doubles --------------------------- */

static int write_all(const clap_ostream_t *s, const void *data, uint64_t size) {
    const char *bytes = (const char *)data;
    while (size > 0) {
        const int64_t n = s->write(s, bytes, size);
        if (n <= 0) return 0;
        bytes += n;
        size -= (uint64_t)n;
    }
    return 1;
}

static int read_all(const clap_istream_t *s, void *data, uint64_t size) {
    char *bytes = (char *)data;
    while (size > 0) {
        const int64_t n = s->read(s, bytes, size);
        if (n <= 0) return 0;
        bytes += n;
        size -= (uint64_t)n;
    }
    return 1;
}

static bool CLAP_ABI state_save(const clap_plugin_t *plugin, const clap_ostream_t *stream) {
    pedal *p = self_of(plugin);
    const uint32_t header[2] = {STATE_VERSION, p->kind->param_count};
    if (!write_all(stream, header, sizeof header)) return false;
    for (uint32_t i = 0; i < p->kind->param_count; i++) {
        const double v = atomic_load(&p->values[p->kind->params[i].id]);
        if (!write_all(stream, &v, sizeof v)) return false;
    }
    return true;
}

static bool CLAP_ABI state_load(const clap_plugin_t *plugin, const clap_istream_t *stream) {
    pedal *p = self_of(plugin);
    uint32_t header[2];
    if (!read_all(stream, header, sizeof header) || header[0] != STATE_VERSION) return false;
    /* A state from a version with fewer parameters loads what it has; the rest keep
     * their values. */
    for (uint32_t i = 0; i < header[1]; i++) {
        double v;
        if (!read_all(stream, &v, sizeof v)) return false;
        if (i < p->kind->param_count) store_value(p, p->kind->params[i].id, v);
    }
    atomic_store(&p->dirty, 1);
    return true;
}

static const clap_plugin_state_t state_ext = {.save = state_save, .load = state_load};

/* ---- Lifecycle ----------------------------------------------------------------------- */

static bool CLAP_ABI plugin_init(const clap_plugin_t *plugin) {
    (void)plugin;
    return true;
}

static void CLAP_ABI plugin_deactivate(const clap_plugin_t *plugin) {
    pedal *p = self_of(plugin);
    tonewire_effect_destroy(p->effect);
    p->effect = NULL;
    free(p->scratch);
    p->scratch = NULL;
}

static void CLAP_ABI plugin_destroy(const clap_plugin_t *plugin) {
    plugin_deactivate(plugin);
    free(self_of(plugin));
}

static bool CLAP_ABI plugin_activate(const clap_plugin_t *plugin, double sample_rate, uint32_t min_frames,
                                     uint32_t max_frames) {
    (void)min_frames;
    pedal *p = self_of(plugin);
    p->effect = tonewire_effect_create(p->kind->effect_type, sample_rate);
    p->scratch = (float *)calloc(max_frames ? max_frames : 1, sizeof(float));
    if (!p->effect || !p->scratch) {
        plugin_deactivate(plugin);
        return false;
    }
    p->max_frames = max_frames;
    push_all(p);
    tonewire_effect_reset(p->effect);
    atomic_store(&p->dirty, 0);
    return true;
}

static bool CLAP_ABI plugin_start(const clap_plugin_t *plugin) {
    (void)plugin;
    return true;
}

static void CLAP_ABI plugin_stop(const clap_plugin_t *plugin) { (void)plugin; }

static void CLAP_ABI plugin_reset(const clap_plugin_t *plugin) {
    pedal *p = self_of(plugin);
    if (p->effect) tonewire_effect_reset(p->effect);
}

static void process_span(pedal *p, const clap_process_t *process, uint32_t from, uint32_t to) {
    if (to <= from) return;
    const clap_audio_buffer_t *in = process->audio_inputs_count ? &process->audio_inputs[0] : NULL;
    const clap_audio_buffer_t *out = &process->audio_outputs[0];
    const uint32_t channels = out->channel_count;
    const uint32_t n = to - from;

    /* Input to output first (unless the host gave one buffer for both), then in place. */
    for (uint32_t ch = 0; ch < channels; ch++) {
        float *dst = out->data32[ch] + from;
        const float *src = (in && in->data32 && ch < in->channel_count) ? in->data32[ch] + from : NULL;
        if (!src) memset(dst, 0, n * sizeof(float));
        else if (src != dst) memcpy(dst, src, n * sizeof(float));
    }
    float *left = out->data32[0] + from;
    float *right = channels > 1 ? out->data32[1] + from : NULL;
    if (!right) {
        memcpy(p->scratch, left, n * sizeof(float));
        right = p->scratch;
    }
    tonewire_effect_process(p->effect, left, right, (int)n);
}

static clap_process_status CLAP_ABI plugin_process(const clap_plugin_t *plugin, const clap_process_t *process) {
    pedal *p = self_of(plugin);
    if (!p->effect) return CLAP_PROCESS_ERROR;
    if (atomic_exchange(&p->dirty, 0)) push_all(p);

    const uint32_t frames = process->frames_count;
    const int has_audio = process->audio_outputs_count > 0 && process->audio_outputs[0].data32 &&
                          process->audio_outputs[0].channel_count > 0 && frames <= p->max_frames;
    const clap_input_events_t *in = process->in_events;
    const uint32_t events = in ? in->size(in) : 0;

    /* Parameter changes land at the sample they were sent for: run up to each event,
     * apply it, carry on. Events arrive sorted by time. */
    uint32_t pos = 0;
    for (uint32_t i = 0; i < events; i++) {
        const clap_event_header_t *h = in->get(in, i);
        const uint32_t at = h->time < frames ? h->time : frames;
        if (has_audio) process_span(p, process, pos, at);
        pos = at > pos ? at : pos;
        if (h->space_id != CLAP_CORE_EVENT_SPACE_ID || h->type != CLAP_EVENT_PARAM_VALUE) continue;
        const clap_event_param_value_t *e = (const clap_event_param_value_t *)h;
        const pedal_param *param = store_value(p, e->param_id, e->value);
        if (param) tonewire_effect_set_param(p->effect, (int)param->id, (float)atomic_load(&p->values[param->id]));
    }
    if (has_audio) process_span(p, process, pos, frames);
    return CLAP_PROCESS_CONTINUE;
}

static const void *CLAP_ABI plugin_get_extension(const clap_plugin_t *plugin, const char *id) {
    (void)plugin;
    if (strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &audio_ports_ext;
    if (strcmp(id, CLAP_EXT_PARAMS) == 0) return &params_ext;
    if (strcmp(id, CLAP_EXT_STATE) == 0) return &state_ext;
    return NULL;
}

static void CLAP_ABI plugin_on_main_thread(const clap_plugin_t *plugin) { (void)plugin; }

static const clap_plugin_t *create_pedal(const pedal_kind *kind) {
    pedal *p = (pedal *)calloc(1, sizeof *p);
    if (!p) return NULL;
    p->kind = kind;
    for (uint32_t i = 0; i < kind->param_count; i++) atomic_store(&p->values[kind->params[i].id], kind->params[i].def);
    p->plugin.desc = kind->descriptor;
    p->plugin.plugin_data = p;
    p->plugin.init = plugin_init;
    p->plugin.destroy = plugin_destroy;
    p->plugin.activate = plugin_activate;
    p->plugin.deactivate = plugin_deactivate;
    p->plugin.start_processing = plugin_start;
    p->plugin.stop_processing = plugin_stop;
    p->plugin.reset = plugin_reset;
    p->plugin.process = plugin_process;
    p->plugin.get_extension = plugin_get_extension;
    p->plugin.on_main_thread = plugin_on_main_thread;
    return &p->plugin;
}

/* ---- Factory and entry ------------------------------------------------------------------ */

static uint32_t CLAP_ABI factory_count(const clap_plugin_factory_t *factory) {
    (void)factory;
    return KIND_COUNT;
}

static const clap_plugin_descriptor_t *CLAP_ABI factory_descriptor(const clap_plugin_factory_t *factory,
                                                                  uint32_t index) {
    (void)factory;
    return index < KIND_COUNT ? kinds[index].descriptor : NULL;
}

static const clap_plugin_t *CLAP_ABI factory_create(const clap_plugin_factory_t *factory, const clap_host_t *host,
                                                    const char *plugin_id) {
    (void)factory;
    if (!host || !plugin_id || !clap_version_is_compatible(host->clap_version)) return NULL;
    for (uint32_t i = 0; i < KIND_COUNT; i++) {
        if (strcmp(plugin_id, kinds[i].descriptor->id) == 0) return create_pedal(&kinds[i]);
    }
    return NULL;
}

static const clap_plugin_factory_t factory = {
    .get_plugin_count = factory_count,
    .get_plugin_descriptor = factory_descriptor,
    .create_plugin = factory_create,
};

static bool CLAP_ABI entry_init(const char *path) {
    (void)path;
    return true;
}

static void CLAP_ABI entry_deinit(void) {}

static const void *CLAP_ABI entry_get_factory(const char *id) {
    return strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &factory : NULL;
}

CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    .clap_version = CLAP_VERSION_INIT,
    .init = entry_init,
    .deinit = entry_deinit,
    .get_factory = entry_get_factory,
};
