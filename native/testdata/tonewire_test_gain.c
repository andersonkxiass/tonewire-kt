// SPDX-License-Identifier: MIT
/*
 * A minimal CLAP plugin, built only to test the host against.
 *
 * Hosting is not something that can be checked against a fake — the whole question is
 * whether a real plugin binary, loaded through dlopen and driven through the real ABI,
 * produces sound. Depending on whatever happens to be installed on the machine would
 * make the test unrepeatable, so the fixture is a plugin of our own: one parameter,
 * one obvious audible effect, nothing else.
 *
 * "Gain" is chosen because the assertion is unambiguous — set it to 0.5 and the output
 * must be exactly half the input, which no amount of accidental pass-through could fake.
 *
 * Not shipped. Built by build-clap-test-plugin-macos.sh into a .clap bundle beside this
 * file, and only ever loaded by tests.
 */

#include <clap/clap.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_GAIN_ID "io.github.andersonkxiass.tonewire.test.gain"
#define TEST_GAIN_PARAM 0

typedef struct {
    clap_plugin_t plugin;
    double gain;
} test_gain;

/* --- audio ports --------------------------------------------------- */

static uint32_t CLAP_ABI ports_count(const clap_plugin_t *plugin, bool is_input) {
    (void)plugin;
    (void)is_input;
    return 1;
}

static bool CLAP_ABI ports_get(const clap_plugin_t *plugin,
                               uint32_t index,
                               bool is_input,
                               clap_audio_port_info_t *info) {
    (void)plugin;
    if (index != 0) return false;
    info->id = is_input ? 0 : 1;
    snprintf(info->name, sizeof(info->name), "%s", is_input ? "In" : "Out");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}

static const clap_plugin_audio_ports_t audio_ports_ext = {
    .count = ports_count,
    .get = ports_get,
};

/* --- params -------------------------------------------------------- */

static uint32_t CLAP_ABI params_count(const clap_plugin_t *plugin) {
    (void)plugin;
    return 1;
}

static bool CLAP_ABI params_get_info(const clap_plugin_t *plugin,
                                     uint32_t index,
                                     clap_param_info_t *info) {
    (void)plugin;
    if (index != 0) return false;
    memset(info, 0, sizeof(*info));
    info->id = TEST_GAIN_PARAM;
    info->flags = CLAP_PARAM_IS_AUTOMATABLE;
    snprintf(info->name, sizeof(info->name), "Gain");
    info->min_value = 0.0;
    info->max_value = 2.0;
    info->default_value = 1.0;
    return true;
}

static bool CLAP_ABI params_get_value(const clap_plugin_t *plugin,
                                      clap_id param_id,
                                      double *out_value) {
    if (param_id != TEST_GAIN_PARAM) return false;
    *out_value = ((test_gain *)plugin->plugin_data)->gain;
    return true;
}

static bool CLAP_ABI params_value_to_text(const clap_plugin_t *plugin,
                                          clap_id param_id,
                                          double value,
                                          char *out,
                                          uint32_t size) {
    (void)plugin;
    if (param_id != TEST_GAIN_PARAM) return false;
    snprintf(out, size, "%.2f", value);
    return true;
}

static bool CLAP_ABI params_text_to_value(const clap_plugin_t *plugin,
                                          clap_id param_id,
                                          const char *text,
                                          double *out) {
    (void)plugin;
    (void)param_id;
    (void)text;
    (void)out;
    return false;
}

static void CLAP_ABI params_flush(const clap_plugin_t *plugin,
                                  const clap_input_events_t *in,
                                  const clap_output_events_t *out) {
    (void)out;
    test_gain *self = (test_gain *)plugin->plugin_data;
    const uint32_t count = in->size(in);
    for (uint32_t i = 0; i < count; i++) {
        const clap_event_header_t *header = in->get(in, i);
        if (header->space_id == CLAP_CORE_EVENT_SPACE_ID &&
            header->type == CLAP_EVENT_PARAM_VALUE) {
            const clap_event_param_value_t *event = (const clap_event_param_value_t *)header;
            if (event->param_id == TEST_GAIN_PARAM) self->gain = event->value;
        }
    }
}

static const clap_plugin_params_t params_ext = {
    .count = params_count,
    .get_info = params_get_info,
    .get_value = params_get_value,
    .value_to_text = params_value_to_text,
    .text_to_value = params_text_to_value,
    .flush = params_flush,
};

/* --- gui ------------------------------------------------------------ */
/*
 * Advertised but not drawn. The host's job is to ask the right questions in the right
 * order and keep track of what it opened; actually putting pixels on screen is AppKit's,
 * and testing AppKit is not this fixture's business. Floating is claimed because that is
 * the mode where the host creates no window of its own.
 */

static bool CLAP_ABI gui_is_api_supported(const clap_plugin_t *plugin,
                                          const char *api,
                                          bool is_floating) {
    (void)plugin;
    return is_floating && strcmp(api, CLAP_WINDOW_API_COCOA) == 0;
}

static bool CLAP_ABI gui_get_preferred_api(const clap_plugin_t *plugin,
                                           const char **api,
                                           bool *is_floating) {
    (void)plugin;
    *api = CLAP_WINDOW_API_COCOA;
    *is_floating = true;
    return true;
}

static bool CLAP_ABI gui_create(const clap_plugin_t *plugin, const char *api, bool is_floating) {
    (void)plugin;
    return is_floating && strcmp(api, CLAP_WINDOW_API_COCOA) == 0;
}

static void CLAP_ABI gui_destroy(const clap_plugin_t *plugin) { (void)plugin; }

static bool CLAP_ABI gui_get_size(const clap_plugin_t *plugin, uint32_t *w, uint32_t *h) {
    (void)plugin;
    *w = 320;
    *h = 200;
    return true;
}

static bool CLAP_ABI gui_no_op_window(const clap_plugin_t *plugin, const clap_window_t *window) {
    (void)plugin;
    (void)window;
    return true;
}

static void CLAP_ABI gui_suggest_title(const clap_plugin_t *plugin, const char *title) {
    (void)plugin;
    (void)title;
}

static bool CLAP_ABI gui_show(const clap_plugin_t *plugin) { (void)plugin; return true; }
static bool CLAP_ABI gui_hide(const clap_plugin_t *plugin) { (void)plugin; return true; }

static const clap_plugin_gui_t gui_ext = {
    .is_api_supported = gui_is_api_supported,
    .get_preferred_api = gui_get_preferred_api,
    .create = gui_create,
    .destroy = gui_destroy,
    .set_scale = NULL,
    .get_size = gui_get_size,
    .can_resize = NULL,
    .get_resize_hints = NULL,
    .adjust_size = NULL,
    .set_size = NULL,
    .set_parent = gui_no_op_window,
    .set_transient = gui_no_op_window,
    .suggest_title = gui_suggest_title,
    .show = gui_show,
    .hide = gui_hide,
};

/* --- plugin -------------------------------------------------------- */

static bool CLAP_ABI plugin_init(const clap_plugin_t *plugin) {
    (void)plugin;
    return true;
}

static void CLAP_ABI plugin_destroy(const clap_plugin_t *plugin) {
    free(plugin->plugin_data);
}

static bool CLAP_ABI plugin_activate(const clap_plugin_t *plugin,
                                     double sample_rate,
                                     uint32_t min_frames,
                                     uint32_t max_frames) {
    (void)plugin;
    (void)sample_rate;
    (void)min_frames;
    (void)max_frames;
    return true;
}

static void CLAP_ABI plugin_deactivate(const clap_plugin_t *plugin) { (void)plugin; }
static bool CLAP_ABI plugin_start(const clap_plugin_t *plugin) { (void)plugin; return true; }
static void CLAP_ABI plugin_stop(const clap_plugin_t *plugin) { (void)plugin; }

static void CLAP_ABI plugin_reset(const clap_plugin_t *plugin) {
    ((test_gain *)plugin->plugin_data)->gain = 1.0;
}

static clap_process_status CLAP_ABI plugin_process(const clap_plugin_t *plugin,
                                                   const clap_process_t *process) {
    test_gain *self = (test_gain *)plugin->plugin_data;

    if (process->in_events) params_flush(plugin, process->in_events, process->out_events);

    if (process->audio_outputs_count < 1 || !process->audio_outputs[0].data32) {
        return CLAP_PROCESS_CONTINUE;
    }

    const float gain = (float)self->gain;
    for (uint32_t ch = 0; ch < process->audio_outputs[0].channel_count; ch++) {
        float *out = process->audio_outputs[0].data32[ch];
        const float *in = (process->audio_inputs_count > 0 && process->audio_inputs[0].data32)
                              ? process->audio_inputs[0].data32[ch]
                              : out;
        for (uint32_t i = 0; i < process->frames_count; i++) out[i] = in[i] * gain;
    }
    return CLAP_PROCESS_CONTINUE;
}

static const void *CLAP_ABI plugin_get_extension(const clap_plugin_t *plugin, const char *id) {
    (void)plugin;
    if (strcmp(id, CLAP_EXT_PARAMS) == 0) return &params_ext;
    if (strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &audio_ports_ext;
    if (strcmp(id, CLAP_EXT_GUI) == 0) return &gui_ext;
    return NULL;
}

static void CLAP_ABI plugin_on_main_thread(const clap_plugin_t *plugin) { (void)plugin; }

static const char *const features[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, NULL};

static const clap_plugin_descriptor_t descriptor = {
    .clap_version = CLAP_VERSION_INIT,
    .id = TEST_GAIN_ID,
    .name = "Tonewire Test Gain",
    .vendor = "Tonewire",
    .url = "",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "Test fixture: multiplies by a gain parameter.",
    .features = features,
};

/* ==================================================================== */
/* Second plugin: a note-driven sine, to test instrument hosting.        */
/*                                                                       */
/* Same reasoning as the gain: an instrument's job is to turn notes into */
/* audio, so the fixture does exactly that and no more. A sine at the    */
/* note's own frequency makes the assertion checkable — silence before   */
/* the note, tone after it, silence again once it is released.           */
/* ==================================================================== */

#define TEST_TONE_ID "io.github.andersonkxiass.tonewire.test.tone"

typedef struct {
    clap_plugin_t plugin;
    double sample_rate;
    double phase;
    double base_frequency; /* the note as written */
    double frequency;      /* after any bend */
    double amplitude;
    double tuning;         /* semitones, from a note expression */
    int active_key;
} test_tone;

static uint32_t CLAP_ABI tone_note_ports_count(const clap_plugin_t *plugin, bool is_input) {
    (void)plugin;
    return is_input ? 1 : 0;
}

static bool CLAP_ABI tone_note_ports_get(const clap_plugin_t *plugin,
                                         uint32_t index,
                                         bool is_input,
                                         clap_note_port_info_t *info) {
    (void)plugin;
    if (!is_input || index != 0) return false;
    info->id = 0;
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    snprintf(info->name, sizeof(info->name), "Notes");
    return true;
}

static const clap_plugin_note_ports_t tone_note_ports_ext = {
    .count = tone_note_ports_count,
    .get = tone_note_ports_get,
};

static uint32_t CLAP_ABI tone_ports_count(const clap_plugin_t *plugin, bool is_input) {
    (void)plugin;
    return is_input ? 0 : 1; /* an instrument generates; it takes no audio in */
}

static bool CLAP_ABI tone_ports_get(const clap_plugin_t *plugin,
                                    uint32_t index,
                                    bool is_input,
                                    clap_audio_port_info_t *info) {
    (void)plugin;
    if (is_input || index != 0) return false;
    info->id = 0;
    snprintf(info->name, sizeof(info->name), "Out");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}

static const clap_plugin_audio_ports_t tone_audio_ports_ext = {
    .count = tone_ports_count,
    .get = tone_ports_get,
};

static bool CLAP_ABI tone_init(const clap_plugin_t *plugin) { (void)plugin; return true; }
static void CLAP_ABI tone_destroy(const clap_plugin_t *plugin) { free(plugin->plugin_data); }

static bool CLAP_ABI tone_activate(const clap_plugin_t *plugin,
                                   double sample_rate,
                                   uint32_t min_frames,
                                   uint32_t max_frames) {
    (void)min_frames;
    (void)max_frames;
    ((test_tone *)plugin->plugin_data)->sample_rate = sample_rate;
    return true;
}

static void CLAP_ABI tone_deactivate(const clap_plugin_t *plugin) { (void)plugin; }
static bool CLAP_ABI tone_start(const clap_plugin_t *plugin) { (void)plugin; return true; }
static void CLAP_ABI tone_stop(const clap_plugin_t *plugin) { (void)plugin; }

static void CLAP_ABI tone_reset(const clap_plugin_t *plugin) {
    test_tone *self = (test_tone *)plugin->plugin_data;
    self->amplitude = 0.0;
    self->phase = 0.0;
    self->tuning = 0.0;
    self->active_key = -1;
}

static clap_process_status CLAP_ABI tone_process(const clap_plugin_t *plugin,
                                                 const clap_process_t *process) {
    test_tone *self = (test_tone *)plugin->plugin_data;

    if (process->in_events) {
        const uint32_t count = process->in_events->size(process->in_events);
        for (uint32_t i = 0; i < count; i++) {
            const clap_event_header_t *header = process->in_events->get(process->in_events, i);
            if (!header || header->space_id != CLAP_CORE_EVENT_SPACE_ID) continue;

            if (header->type == CLAP_EVENT_NOTE_ON) {
                const clap_event_note_t *note = (const clap_event_note_t *)header;
                self->active_key = note->key;
                /* Equal temperament from A440, so the test can check the pitch. */
                self->base_frequency = 440.0 * pow(2.0, (note->key - 69) / 12.0);
                self->frequency = self->base_frequency * pow(2.0, self->tuning / 12.0);
                self->amplitude = note->velocity;
                self->phase = 0.0;
            } else if (header->type == CLAP_EVENT_NOTE_EXPRESSION) {
                /* Bend, expressed the way CLAP does it: semitones of tuning applied to
                 * the notes sounding on the channel. */
                const clap_event_note_expression_t *ex =
                    (const clap_event_note_expression_t *)header;
                if (ex->expression_id == CLAP_NOTE_EXPRESSION_TUNING) {
                    self->tuning = ex->value;
                    self->frequency = self->base_frequency * pow(2.0, self->tuning / 12.0);
                }
            } else if (header->type == CLAP_EVENT_NOTE_OFF) {
                /* Note-off only, and only for the key actually held. NOTE_CHOKE is
                 * deliberately ignored: a real plugin ignored it too and left a chord
                 * ringing for ever, so the fixture behaves the same way and the host
                 * cannot quietly go back to relying on it. */
                const clap_event_note_t *note = (const clap_event_note_t *)header;
                if (note->key == self->active_key) {
                    self->amplitude = 0.0;
                    self->active_key = -1;
                }
            }
        }
    }

    if (process->audio_outputs_count < 1 || !process->audio_outputs[0].data32) {
        return CLAP_PROCESS_CONTINUE;
    }

    float *left = process->audio_outputs[0].data32[0];
    float *right = process->audio_outputs[0].channel_count > 1
                       ? process->audio_outputs[0].data32[1]
                       : left;

    const double step = 6.283185307179586 * self->frequency / self->sample_rate;
    for (uint32_t i = 0; i < process->frames_count; i++) {
        const float sample = (float)(sin(self->phase) * self->amplitude);
        left[i] = sample;
        if (right != left) right[i] = sample;
        self->phase += step;
        if (self->phase > 6.283185307179586) self->phase -= 6.283185307179586;
    }
    return CLAP_PROCESS_CONTINUE;
}

static const void *CLAP_ABI tone_get_extension(const clap_plugin_t *plugin, const char *id) {
    (void)plugin;
    if (strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &tone_audio_ports_ext;
    if (strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &tone_note_ports_ext;
    /* The instrument advertises an editor too, so a host that only shows editors for
     * effects would be caught. */
    if (strcmp(id, CLAP_EXT_GUI) == 0) return &gui_ext;
    return NULL;
}

static void CLAP_ABI tone_on_main_thread(const clap_plugin_t *plugin) { (void)plugin; }

static const char *const tone_features[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, NULL};

static const clap_plugin_descriptor_t tone_descriptor = {
    .clap_version = CLAP_VERSION_INIT,
    .id = TEST_TONE_ID,
    .name = "Tonewire Test Tone",
    .vendor = "Tonewire",
    .url = "",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "Test fixture: a sine at the note's pitch.",
    .features = tone_features,
};

static const clap_plugin_t *tone_create(void) {
    test_tone *self = (test_tone *)calloc(1, sizeof(test_tone));
    if (!self) return NULL;
    self->sample_rate = 44100.0;
    self->active_key = -1;
    self->plugin.desc = &tone_descriptor;
    self->plugin.plugin_data = self;
    self->plugin.init = tone_init;
    self->plugin.destroy = tone_destroy;
    self->plugin.activate = tone_activate;
    self->plugin.deactivate = tone_deactivate;
    self->plugin.start_processing = tone_start;
    self->plugin.stop_processing = tone_stop;
    self->plugin.reset = tone_reset;
    self->plugin.process = tone_process;
    self->plugin.get_extension = tone_get_extension;
    self->plugin.on_main_thread = tone_on_main_thread;
    return &self->plugin;
}

/* --- multi-output instrument --------------------------------------- */

/*
 * An instrument with several output buses, like a drum plugin with a bus per drum.
 *
 * Each bus emits a constant of its own — bus 0 is 0.1, bus 1 is 0.2, and so on — because
 * the question a host has to answer about multi-output is *which bus went where*, and a
 * constant answers it exactly. A sine would only show that something arrived.
 */
#define TEST_MULTI_ID "io.github.andersonkxiass.tonewire.test.multi"
#define TEST_MULTI_BUSES 3

typedef struct {
    clap_plugin_t plugin;
    int sounding;
} test_multi;

static uint32_t CLAP_ABI multi_ports_count(const clap_plugin_t *plugin, bool is_input) {
    (void)plugin;
    return is_input ? 0 : TEST_MULTI_BUSES;
}

static bool CLAP_ABI multi_ports_get(const clap_plugin_t *plugin,
                                     uint32_t index,
                                     bool is_input,
                                     clap_audio_port_info_t *info) {
    (void)plugin;
    if (is_input || index >= TEST_MULTI_BUSES) return false;
    info->id = index;
    snprintf(info->name, sizeof(info->name), "Bus %u", index + 1);
    info->flags = index == 0 ? CLAP_AUDIO_PORT_IS_MAIN : 0;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}

static const clap_plugin_audio_ports_t multi_audio_ports_ext = {
    .count = multi_ports_count,
    .get = multi_ports_get,
};

static bool CLAP_ABI multi_init(const clap_plugin_t *plugin) { (void)plugin; return true; }
static void CLAP_ABI multi_destroy(const clap_plugin_t *plugin) { free(plugin->plugin_data); }
static bool CLAP_ABI multi_activate(const clap_plugin_t *plugin, double sr, uint32_t lo, uint32_t hi) {
    (void)plugin; (void)sr; (void)lo; (void)hi;
    return true;
}
static void CLAP_ABI multi_deactivate(const clap_plugin_t *plugin) { (void)plugin; }
static bool CLAP_ABI multi_start(const clap_plugin_t *plugin) { (void)plugin; return true; }
static void CLAP_ABI multi_stop(const clap_plugin_t *plugin) { (void)plugin; }
static void CLAP_ABI multi_reset(const clap_plugin_t *plugin) { (void)plugin; }
static void CLAP_ABI multi_on_main_thread(const clap_plugin_t *plugin) { (void)plugin; }

static clap_process_status CLAP_ABI multi_process(const clap_plugin_t *plugin,
                                                  const clap_process_t *process) {
    test_multi *self = (test_multi *)plugin->plugin_data;

    if (process->in_events) {
        const uint32_t count = process->in_events->size(process->in_events);
        for (uint32_t i = 0; i < count; i++) {
            const clap_event_header_t *header = process->in_events->get(process->in_events, i);
            if (!header || header->space_id != CLAP_CORE_EVENT_SPACE_ID) continue;
            if (header->type == CLAP_EVENT_NOTE_ON) self->sounding = 1;
            else if (header->type == CLAP_EVENT_NOTE_OFF) self->sounding = 0;
        }
    }

    for (uint32_t bus = 0; bus < process->audio_outputs_count; bus++) {
        const clap_audio_buffer_t *out = &process->audio_outputs[bus];
        if (!out->data32) continue;
        const float value = self->sounding ? 0.1f * (float)(bus + 1) : 0.0f;
        for (uint32_t ch = 0; ch < out->channel_count; ch++) {
            for (uint32_t i = 0; i < process->frames_count; i++) out->data32[ch][i] = value;
        }
    }
    return CLAP_PROCESS_CONTINUE;
}

static const void *CLAP_ABI multi_get_extension(const clap_plugin_t *plugin, const char *id) {
    (void)plugin;
    if (strcmp(id, CLAP_EXT_AUDIO_PORTS) == 0) return &multi_audio_ports_ext;
    if (strcmp(id, CLAP_EXT_NOTE_PORTS) == 0) return &tone_note_ports_ext;
    return NULL;
}

static const char *const multi_features[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, NULL};

static const clap_plugin_descriptor_t multi_descriptor = {
    .clap_version = CLAP_VERSION_INIT,
    .id = TEST_MULTI_ID,
    .name = "Tonewire Test Multi",
    .vendor = "Tonewire",
    .url = "",
    .manual_url = "",
    .support_url = "",
    .version = "1.0.0",
    .description = "Test fixture: three output buses, each a constant of its own.",
    .features = multi_features,
};

static const clap_plugin_t *multi_create(void) {
    test_multi *self = (test_multi *)calloc(1, sizeof(test_multi));
    if (!self) return NULL;
    self->plugin.desc = &multi_descriptor;
    self->plugin.plugin_data = self;
    self->plugin.init = multi_init;
    self->plugin.destroy = multi_destroy;
    self->plugin.activate = multi_activate;
    self->plugin.deactivate = multi_deactivate;
    self->plugin.start_processing = multi_start;
    self->plugin.stop_processing = multi_stop;
    self->plugin.reset = multi_reset;
    self->plugin.process = multi_process;
    self->plugin.get_extension = multi_get_extension;
    self->plugin.on_main_thread = multi_on_main_thread;
    return &self->plugin;
}

/* --- factory ------------------------------------------------------- */

static uint32_t CLAP_ABI factory_count(const clap_plugin_factory_t *factory) {
    (void)factory;
    return 3;
}

static const clap_plugin_descriptor_t *CLAP_ABI factory_descriptor(
    const clap_plugin_factory_t *factory, uint32_t index) {
    (void)factory;
    if (index == 0) return &descriptor;
    if (index == 1) return &tone_descriptor;
    if (index == 2) return &multi_descriptor;
    return NULL;
}

static const clap_plugin_t *CLAP_ABI factory_create(const clap_plugin_factory_t *factory,
                                                    const clap_host_t *host,
                                                    const char *plugin_id) {
    (void)factory;
    (void)host;
    if (!plugin_id) return NULL;
    if (strcmp(plugin_id, TEST_TONE_ID) == 0) return tone_create();
    if (strcmp(plugin_id, TEST_MULTI_ID) == 0) return multi_create();
    if (strcmp(plugin_id, TEST_GAIN_ID) != 0) return NULL;

    test_gain *self = (test_gain *)calloc(1, sizeof(test_gain));
    if (!self) return NULL;
    self->gain = 1.0;
    self->plugin.desc = &descriptor;
    self->plugin.plugin_data = self;
    self->plugin.init = plugin_init;
    self->plugin.destroy = plugin_destroy;
    self->plugin.activate = plugin_activate;
    self->plugin.deactivate = plugin_deactivate;
    self->plugin.start_processing = plugin_start;
    self->plugin.stop_processing = plugin_stop;
    self->plugin.reset = plugin_reset;
    self->plugin.process = plugin_process;
    self->plugin.get_extension = plugin_get_extension;
    self->plugin.on_main_thread = plugin_on_main_thread;
    return &self->plugin;
}

static const clap_plugin_factory_t factory = {
    .get_plugin_count = factory_count,
    .get_plugin_descriptor = factory_descriptor,
    .create_plugin = factory_create,
};

/* --- entry --------------------------------------------------------- */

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
