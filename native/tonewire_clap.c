// SPDX-License-Identifier: MIT
/*
 * CLAP host. See tonewire_clap.h for what this is and is not.
 */

#include "tonewire_clap.h"

#include <clap/clap.h>

#include "tonewire_platform_window.h"

#include <dirent.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#endif

/*
 * How many of a plugin's output buses can reach the mixer.
 *
 * A large drum instrument offers a bus per drum and can exceed this; the extras are
 * rendered and discarded rather than refused, because a plugin whose sixteenth bus is
 * unreachable is still a plugin worth playing.
 */
#define TONEWIRE_CLAP_MAX_OUT_PAIRS 16

#define TONEWIRE_CLAP_MAX_PLUGINS 512
#define TONEWIRE_CLAP_MAX_EVENTS 256
#define TONEWIRE_CLAP_ID_LEN 256
/* Matches PitchBend.RANGE_SEMITONES in Kotlin — the range the score bends against. */
#define TONEWIRE_BEND_RANGE_SEMITONES 12.0
#define TONEWIRE_CLAP_NAME_LEN 128

/* ------------------------------------------------------------------ */
/* Scanning                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    char id[TONEWIRE_CLAP_ID_LEN];
    char name[TONEWIRE_CLAP_NAME_LEN];
    char vendor[TONEWIRE_CLAP_NAME_LEN];
    char path[1024];
    int is_instrument;
} tonewire_clap_entry_info;

struct tonewire_clap_scan {
    tonewire_clap_entry_info entries[TONEWIRE_CLAP_MAX_PLUGINS];
    uint32_t count;
};

static void copy_string(char *dst, size_t size, const char *src) {
    if (!src) {
        dst[0] = '\0';
        return;
    }
    strncpy(dst, src, size - 1);
    dst[size - 1] = '\0';
}

#ifdef __APPLE__
/*
 * The executable the bundle's Info.plist names (CFBundleExecutable), as the system
 * resolves it. Returns 0 and fills `out`, or -1 when the bundle has no Info.plist or it
 * names no executable that exists.
 */
static int bundle_executable(const char *bundle, char *out, size_t size) {
    int result = -1;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, (const UInt8 *)bundle, (CFIndex)strlen(bundle), true);
    if (!url) return -1;
    CFBundleRef ref = CFBundleCreate(kCFAllocatorDefault, url);
    if (ref) {
        CFURLRef exe = CFBundleCopyExecutableURL(ref);
        if (exe) {
            struct stat info;
            if (CFURLGetFileSystemRepresentation(exe, true, (UInt8 *)out, (CFIndex)size) &&
                stat(out, &info) == 0 && S_ISREG(info.st_mode)) {
                result = 0;
            }
            CFRelease(exe);
        }
        CFRelease(ref);
    }
    CFRelease(url);
    return result;
}
#endif

/*
 * A .clap on macOS is a bundle directory; the binary sits inside it under Contents/MacOS,
 * named by CFBundleExecutable in its Info.plist - which need not match the bundle's own
 * name ("My Plugin.clap" commonly holds "MyPlugin"). A bundle without an Info.plist falls
 * back to the bundle's base name. Elsewhere a .clap is the shared library itself. Resolve
 * to whatever dlopen should actually be given.
 */
static int resolve_binary(const char *bundle, char *out, size_t size) {
    struct stat info;
    if (stat(bundle, &info) != 0) return -1;

    if (!S_ISDIR(info.st_mode)) {
        copy_string(out, size, bundle);
        return 0;
    }

#ifdef __APPLE__
    if (bundle_executable(bundle, out, size) == 0) return 0;
#endif

    const char *slash = strrchr(bundle, '/');
    const char *base = slash ? slash + 1 : bundle;
    char stem[512];
    copy_string(stem, sizeof(stem), base);
    char *dot = strrchr(stem, '.');
    if (dot) *dot = '\0';

    snprintf(out, size, "%s/Contents/MacOS/%s", bundle, stem);
    return stat(out, &info) == 0 ? 0 : -1;
}

/* Read every descriptor a bundle offers into the scan. */
static void scan_bundle(struct tonewire_clap_scan *scan, const char *bundle_path) {
    char binary[1280];
    if (resolve_binary(bundle_path, binary, sizeof(binary)) != 0) return;

    void *handle = dlopen(binary, RTLD_LOCAL | RTLD_LAZY);
    if (!handle) return;

    const clap_plugin_entry_t *entry =
        (const clap_plugin_entry_t *)dlsym(handle, "clap_entry");
    if (!entry || !clap_version_is_compatible(entry->clap_version) || !entry->init) {
        dlclose(handle);
        return;
    }

    /* CLAP: init takes the bundle's path on macOS (the library's elsewhere), which is
     * what bundle_path is - a plugin may look for its resources beside it. */
    if (!entry->init(bundle_path)) {
        dlclose(handle);
        return;
    }

    const clap_plugin_factory_t *factory =
        (const clap_plugin_factory_t *)entry->get_factory(CLAP_PLUGIN_FACTORY_ID);
    if (factory) {
        const uint32_t count = factory->get_plugin_count(factory);
        for (uint32_t i = 0; i < count && scan->count < TONEWIRE_CLAP_MAX_PLUGINS; i++) {
            const clap_plugin_descriptor_t *desc = factory->get_plugin_descriptor(factory, i);
            if (!desc || !desc->id) continue;

            tonewire_clap_entry_info *slot = &scan->entries[scan->count++];
            copy_string(slot->id, sizeof(slot->id), desc->id);
            copy_string(slot->name, sizeof(slot->name), desc->name ? desc->name : desc->id);
            copy_string(slot->vendor, sizeof(slot->vendor), desc->vendor ? desc->vendor : "");
            copy_string(slot->path, sizeof(slot->path), bundle_path);

            /* Whether it is an instrument comes from the descriptor, which every plugin
             * fills in. Asking the plugin itself would mean instantiating all of them
             * just to populate a menu — expensive, and on the wrong thread besides. */
            slot->is_instrument = 0;
            for (int f = 0; desc->features && desc->features[f]; f++) {
                if (strcmp(desc->features[f], CLAP_PLUGIN_FEATURE_INSTRUMENT) == 0) {
                    slot->is_instrument = 1;
                    break;
                }
            }
        }
    }

    /* Scanning must not leave the DSO initialised — a plugin is loaded again, properly,
     * only if one of its descriptors is actually instantiated. */
    if (entry->deinit) entry->deinit();
    dlclose(handle);
}

static void scan_directory(struct tonewire_clap_scan *scan, const char *path, int depth) {
    if (depth > 3) return; /* CLAP allows subfolders; do not walk the whole disk */

    DIR *dir = opendir(path);
    if (!dir) return;

    struct dirent *item;
    while ((item = readdir(dir)) != NULL) {
        if (item->d_name[0] == '.') continue;

        char child[1024];
        snprintf(child, sizeof(child), "%s/%s", path, item->d_name);

        const size_t len = strlen(item->d_name);
        if (len > 5 && strcmp(item->d_name + len - 5, ".clap") == 0) {
            scan_bundle(scan, child);
            continue;
        }

        struct stat info;
        if (stat(child, &info) == 0 && S_ISDIR(info.st_mode)) {
            scan_directory(scan, child, depth + 1);
        }
    }
    closedir(dir);
}

/* One extra directory to search, set by the host. See the header. */
static char g_search_path[1024];

void tonewire_clap_set_search_path(const char *path) {
    copy_string(g_search_path, sizeof(g_search_path), path);
}

const char *tonewire_clap_get_search_path(void) {
    return g_search_path;
}

tonewire_clap_scan *tonewire_clap_scan_create(void) {
    struct tonewire_clap_scan *scan =
        (struct tonewire_clap_scan *)calloc(1, sizeof(struct tonewire_clap_scan));
    if (!scan) return NULL;

    if (g_search_path[0]) scan_directory(scan, g_search_path, 0);

    /* The locations CLAP specifies for macOS. */
    const char *home = getenv("HOME");
    if (home) {
        char user_path[1024];
        snprintf(user_path, sizeof(user_path), "%s/Library/Audio/Plug-Ins/CLAP", home);
        scan_directory(scan, user_path, 0);
    }
    scan_directory(scan, "/Library/Audio/Plug-Ins/CLAP", 0);

    return scan;
}

uint32_t tonewire_clap_scan_count(tonewire_clap_scan *scan) {
    return scan ? scan->count : 0;
}

const char *tonewire_clap_scan_id(tonewire_clap_scan *scan, uint32_t index) {
    if (!scan || index >= scan->count) return NULL;
    return scan->entries[index].id;
}

const char *tonewire_clap_scan_name(tonewire_clap_scan *scan, uint32_t index) {
    if (!scan || index >= scan->count) return NULL;
    return scan->entries[index].name;
}

const char *tonewire_clap_scan_vendor(tonewire_clap_scan *scan, uint32_t index) {
    if (!scan || index >= scan->count) return NULL;
    return scan->entries[index].vendor;
}

/* 1 if the plugin declares itself an instrument. */
int tonewire_clap_scan_is_instrument(tonewire_clap_scan *scan, uint32_t index) {
    if (!scan || index >= scan->count) return 0;
    return scan->entries[index].is_instrument;
}

void tonewire_clap_scan_destroy(tonewire_clap_scan *scan) {
    free(scan);
}

/* ------------------------------------------------------------------ */
/* Hosting                                                             */
/* ------------------------------------------------------------------ */

/* Anything that can sit in the queue. The header is first in every CLAP event, so a
 * pointer to the union is a valid pointer to the header. */
typedef union {
    clap_event_header_t header;
    clap_event_param_value_t param;
    clap_event_note_t note;
    clap_event_note_expression_t expression;
    clap_event_midi_t midi;
} tonewire_clap_event;

typedef struct {
    void *library;
    const clap_plugin_entry_t *entry;
    const clap_plugin_t *plugin;
    const clap_plugin_params_t *params;
    const clap_plugin_gui_t *gui;

    /* Editor state. `host_window` is only set for embedded editors — a floating one is
     * the plugin's own window and none of our business. */
    int gui_open;
    int gui_floating;
    void *host_window;

    clap_host_t host;

    double sample_rate;
    uint32_t max_frames;
    int active;
    int processing;

    /* Events handed to the plugin at the top of a block, which is how CLAP wants them —
     * parameter changes rather than a setter called behind its back, and notes rather
     * than anything MIDI-shaped. One queue, because the plugin reads one list. */
    tonewire_clap_event pending[TONEWIRE_CLAP_MAX_EVENTS];
    uint32_t pending_count;

    /* An instrument generates rather than processes: no audio input, and notes arrive
     * for it instead of going to the synth. */
    int is_instrument;

    /* Which keys this instrument has been told to hold. Needed because releasing
     * everything has to be done as explicit note-offs — see tonewire_clap_release_all. */
    unsigned char held[128];

    /* Whether this plugin wants notes as raw MIDI rather than CLAP events. Plugins say
     * which dialects they accept, and a great many — anything JUCE-based — take only
     * MIDI. Sending the wrong one is not something a plugin has to forgive. */
    int midi_dialect;

    /* Planar buffers handed to the plugin. CLAP is planar, and so is our mixer, so
     * these are just pointers into the caller's channels. */
    float *in_channels[2];

    /*
     * Output buses. A drum instrument offers one per drum so each can be mixed on its
     * own, and that is the whole point of hosting one — so the count comes from the
     * plugin rather than being assumed to be one.
     *
     * Every declared port must be given buffers on every block: a plugin indexes
     * `audio_outputs[i]` for its own port i and is entitled to find something there. Where
     * the caller wants a bus, its pointer is used directly and nothing is copied; where it
     * does not, the port renders into scratch and is discarded.
     */
    int out_pairs;
    uint32_t out_channel_count[TONEWIRE_CLAP_MAX_OUT_PAIRS];
    /* What the plugin calls each bus — "Kick", "Snare". Becomes a stem's filename, so it
     * is worth carrying rather than numbering them ourselves. */
    char out_name[TONEWIRE_CLAP_MAX_OUT_PAIRS][CLAP_NAME_SIZE];
    float *out_channels[TONEWIRE_CLAP_MAX_OUT_PAIRS * 2];
    clap_audio_buffer_t out_buffers[TONEWIRE_CLAP_MAX_OUT_PAIRS];
    float *scratch_storage;
    float *scratch[TONEWIRE_CLAP_MAX_OUT_PAIRS * 2];

    int64_t steady_time;
} clap_insert;

/* --- host callbacks ------------------------------------------------ */

/*
 * Host extensions.
 *
 * A plugin must cope with a host that offers none, and the spec says so — but in practice
 * plugins ask for a dozen on startup and behave better for having a few. These three are
 * the ones worth providing early: thread-check because plugin frameworks assert on it,
 * log because otherwise a plugin has no way to tell us why it is unhappy (which cost real
 * time diagnosing a plugin that silently produced nothing), and params so a plugin can
 * report that its own values moved.
 */

static bool CLAP_ABI host_is_main_thread(const clap_host_t *host) {
    (void)host;
    return tonewire_is_main_thread() != 0;
}

static bool CLAP_ABI host_is_audio_thread(const clap_host_t *host) {
    (void)host;
    /* Anything that is not the main thread reaches a plugin only from the render
     * callback, so this is accurate for the one place it matters. */
    return tonewire_is_main_thread() == 0;
}

static const clap_host_thread_check_t host_thread_check = {
    .is_main_thread = host_is_main_thread,
    .is_audio_thread = host_is_audio_thread,
};

static void CLAP_ABI host_log_message(const clap_host_t *host,
                                      clap_log_severity severity,
                                      const char *message) {
    (void)host;
    /* Only complaints: plugins are chatty at info level and this is a shared stdout. */
    if (severity >= CLAP_LOG_WARNING && message) {
        fprintf(stderr, "[clap] %s\n", message);
    }
}

static const clap_host_log_t host_log = {.log = host_log_message};

static void CLAP_ABI host_params_rescan(const clap_host_t *host, clap_param_rescan_flags flags) {
    (void)host;
    (void)flags;
}

static void CLAP_ABI host_params_clear(const clap_host_t *host,
                                       clap_id param_id,
                                       clap_param_clear_flags flags) {
    (void)host;
    (void)param_id;
    (void)flags;
}

static void CLAP_ABI host_params_request_flush(const clap_host_t *host) { (void)host; }

static const clap_host_params_t host_params = {
    .rescan = host_params_rescan,
    .clear = host_params_clear,
    .request_flush = host_params_request_flush,
};

static const void *CLAP_ABI host_get_extension(const clap_host_t *host, const char *id) {
    (void)host;
    if (strcmp(id, CLAP_EXT_THREAD_CHECK) == 0) return &host_thread_check;
    if (strcmp(id, CLAP_EXT_LOG) == 0) return &host_log;
    if (strcmp(id, CLAP_EXT_PARAMS) == 0) return &host_params;
    return NULL;
}

static void CLAP_ABI host_request_restart(const clap_host_t *host) { (void)host; }
static void CLAP_ABI host_request_process(const clap_host_t *host) { (void)host; }
static void CLAP_ABI host_request_callback(const clap_host_t *host) { (void)host; }

/* --- event list ---------------------------------------------------- */

static uint32_t CLAP_ABI in_events_size(const clap_input_events_t *list) {
    const clap_insert *self = (const clap_insert *)list->ctx;
    return self->pending_count;
}

static const clap_event_header_t *CLAP_ABI in_events_get(const clap_input_events_t *list,
                                                         uint32_t index) {
    const clap_insert *self = (const clap_insert *)list->ctx;
    if (index >= self->pending_count) return NULL;
    return &self->pending[index].header;
}

static bool CLAP_ABI out_events_try_push(const clap_output_events_t *list,
                                         const clap_event_header_t *event) {
    (void)list;
    (void)event;
    /* Output events are accepted and dropped: nothing here reacts to a plugin changing
     * its own parameters yet. Returning true keeps well-behaved plugins from retrying. */
    return true;
}

/* --- tonewire_effect vtable ------------------------------------------ */

/*
 * Render one block, filling as many of the plugin's output buses as the caller asked for.
 *
 * `outs` holds 2 pointers per requested pair. Buses the caller did not ask for still get
 * buffers — scratch ones — because a plugin indexes its own ports and is entitled to find
 * something at every index it declared.
 */
static void clap_insert_render(clap_insert *self, float *const *outs, int pairs, int frames) {
    if (!self->plugin) return;

    /* start_processing() is documented [audio-thread], so it happens here on the first
     * block rather than at creation time on the control thread. A real plugin caught this
     * — it refused to run and said so through the log extension. */
    if (!self->processing) {
        if (!self->plugin->start_processing(self->plugin)) return;
        self->processing = 1;
    }

    if (pairs > self->out_pairs) pairs = self->out_pairs;

    self->in_channels[0] = outs[0];
    self->in_channels[1] = outs[1];

    for (int p = 0; p < self->out_pairs; p++) {
        float *l = p < pairs ? outs[p * 2] : self->scratch[p * 2];
        float *r = p < pairs ? outs[p * 2 + 1] : self->scratch[p * 2 + 1];
        self->out_channels[p * 2] = l;
        self->out_channels[p * 2 + 1] = r;

        self->out_buffers[p].data32 = &self->out_channels[p * 2];
        self->out_buffers[p].data64 = NULL;
        self->out_buffers[p].channel_count = self->out_channel_count[p];
        self->out_buffers[p].latency = 0;
        self->out_buffers[p].constant_mask = 0;

        if (self->is_instrument && p < pairs) {
            /* Nothing is being fed in, and whatever was in the buffer is not signal — it
             * is the silent stem this instrument is about to fill. */
            memset(l, 0, (size_t)frames * sizeof(float));
            if (r != l) memset(r, 0, (size_t)frames * sizeof(float));
        }
    }

    clap_audio_buffer_t input = {
        .data32 = self->in_channels,
        .data64 = NULL,
        .channel_count = 2,
        .latency = 0,
        .constant_mask = 0,
    };

    clap_input_events_t in_events = {
        .ctx = self,
        .size = in_events_size,
        .get = in_events_get,
    };
    clap_output_events_t out_events = {
        .ctx = self,
        .try_push = out_events_try_push,
    };

    clap_process_t process = {
        .steady_time = self->steady_time,
        .frames_count = (uint32_t)frames,
        .transport = NULL,
        .audio_inputs = self->is_instrument ? NULL : &input,
        .audio_outputs = self->out_buffers,
        .audio_inputs_count = self->is_instrument ? 0 : 1,
        .audio_outputs_count = (uint32_t)self->out_pairs,
        .in_events = &in_events,
        .out_events = &out_events,
    };

    self->plugin->process(self->plugin, &process);

    /* A mono bus leaves the strip's right channel untouched, which would read as a
     * half-silent stem rather than a centred one. */
    for (int p = 0; p < pairs; p++) {
        if (self->out_channel_count[p] < 2 && outs[p * 2 + 1] != outs[p * 2]) {
            memcpy(outs[p * 2 + 1], outs[p * 2], (size_t)frames * sizeof(float));
        }
    }

    self->steady_time += frames;
    /* Queued changes have now been delivered. */
    self->pending_count = 0;
}

/*
 * Read the plugin's output buses, and make room to render the ones nobody asked for.
 *
 * Every declared port has to be given buffers on every block, so a plugin with four buses
 * feeding a single strip still needs somewhere to put the other three. That scratch is
 * allocated once, here, on the control thread — the audio thread cannot allocate, and
 * discovering the port count mid-block is not an option either.
 *
 * A plugin that declares nothing is treated as having one stereo bus, which is what the
 * host assumed before it asked at all.
 */
static int resolve_output_buses(clap_insert *self) {
    self->out_pairs = 1;
    self->out_channel_count[0] = 2;

    const clap_plugin_audio_ports_t *ports =
        (const clap_plugin_audio_ports_t *)self->plugin->get_extension(self->plugin,
                                                                      CLAP_EXT_AUDIO_PORTS);
    if (ports && ports->count && ports->get) {
        uint32_t count = ports->count(self->plugin, false);
        if (count > TONEWIRE_CLAP_MAX_OUT_PAIRS) count = TONEWIRE_CLAP_MAX_OUT_PAIRS;
        if (count > 0) {
            self->out_pairs = (int)count;
            for (uint32_t i = 0; i < count; i++) {
                clap_audio_port_info_t info;
                memset(&info, 0, sizeof(info));
                const bool known = ports->get(self->plugin, i, false, &info);
                /* A bus with more than two channels is taken as its first two: the mixer
                 * is stereo, and half of a surround bus is better than refusing it. */
                self->out_channel_count[i] =
                    known && info.channel_count > 0
                        ? (info.channel_count > 2 ? 2 : info.channel_count)
                        : 2;
                if (known) copy_string(self->out_name[i], CLAP_NAME_SIZE, info.name);
            }
        }
    }

    if (self->out_pairs <= 1) return 0;

    const size_t channels = (size_t)self->out_pairs * 2;
    self->scratch_storage = (float *)calloc(channels * self->max_frames, sizeof(float));
    if (!self->scratch_storage) return -1;
    for (size_t i = 0; i < channels; i++) {
        self->scratch[i] = self->scratch_storage + i * self->max_frames;
    }
    return 0;
}

/* The ordinary stereo path: the plugin's first output bus, in place. */
static void clap_insert_process(void *state, float *left, float *right, int frames) {
    float *outs[2] = {left, right};
    clap_insert_render((clap_insert *)state, outs, 1, frames);
}

static int clap_insert_output_pairs(void *state) {
    return ((clap_insert *)state)->out_pairs;
}

static void clap_insert_process_multi(void *state, float *const *outs, int pairs, int frames) {
    clap_insert_render((clap_insert *)state, outs, pairs, frames);
}

static void clap_insert_set_param(void *state, int index, float value) {
    clap_insert *self = (clap_insert *)state;
    if (self->pending_count >= TONEWIRE_CLAP_MAX_EVENTS) return;

    clap_event_param_value_t *event = &self->pending[self->pending_count++].param;
    memset(event, 0, sizeof(*event));
    event->header.size = sizeof(*event);
    event->header.time = 0;
    event->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    event->header.type = CLAP_EVENT_PARAM_VALUE;
    event->header.flags = 0;
    /* `index` is the plugin's own stable parameter id, not an ordinal — see the header. */
    event->param_id = (clap_id)index;
    event->cookie = NULL;
    event->note_id = -1;
    event->port_index = -1;
    event->channel = -1;
    event->key = -1;
    event->value = (double)value;
}

static void clap_insert_reset(void *state) {
    clap_insert *self = (clap_insert *)state;
    self->pending_count = 0;
    self->steady_time = 0;
    if (self->plugin && self->plugin->reset) self->plugin->reset(self->plugin);
}

static void gui_close(clap_insert *self);

static void clap_destroy_on_main(void *ctx) {
    clap_insert *self = (clap_insert *)ctx;

    if (self->plugin) {
        /* By now the effect has been pulled out of the graph and handed back, so the
         * audio thread is finished with it and this is the only thread left to call. */
        if (self->processing) self->plugin->stop_processing(self->plugin);
        if (self->active) self->plugin->deactivate(self->plugin);
        self->plugin->destroy(self->plugin);
    }
    if (self->entry && self->entry->deinit) self->entry->deinit();
    if (self->library) dlclose(self->library);
    free(self->scratch_storage);
    free(self);
}

/* destroy() is [main-thread] too, and the editor has to go with it. */
static void clap_insert_destroy(void *state) {
    clap_insert *self = (clap_insert *)state;
    if (!self) return;
    gui_close(self);
    tonewire_run_on_main(clap_destroy_on_main, self);
}

/* --- creation ------------------------------------------------------ */

typedef struct {
    const char *plugin_id;
    double sample_rate;
    uint32_t max_frames;
    int as_instrument;
    tonewire_effect *result;
} create_args;

static void clap_create_on_main(void *ctx);

/*
 * Creating a plugin is main-thread work.
 *
 * clap_plugin.init(), activate() and destroy() are all documented [main-thread], and a
 * real plugin objected to every one of them when they were called from wherever the
 * caller happened to be. Everything below therefore runs on the main thread, which also
 * means the note-port and GUI queries inside it need no hop of their own.
 */
static tonewire_effect *clap_create(const char *plugin_id,
                                  double sample_rate,
                                  uint32_t max_frames,
                                  int as_instrument) {
    create_args args = {plugin_id, sample_rate, max_frames, as_instrument, NULL};
    tonewire_run_on_main(clap_create_on_main, &args);
    return args.result;
}

tonewire_effect *tonewire_clap_create(const char *plugin_id, double sample_rate, uint32_t max_frames) {
    return clap_create(plugin_id, sample_rate, max_frames, 0);
}

tonewire_effect *tonewire_clap_create_instrument(const char *plugin_id,
                                             double sample_rate,
                                             uint32_t max_frames) {
    return clap_create(plugin_id, sample_rate, max_frames, 1);
}

static tonewire_effect *clap_create_locked(const char *plugin_id,
                                         double sample_rate,
                                         uint32_t max_frames,
                                         int as_instrument) {
    if (!plugin_id || sample_rate <= 0.0 || max_frames == 0) return NULL;

    /* Find which bundle offers this id. Rescanning is cheap next to instantiating, and
     * it means the caller only ever has to hold on to an id. */
    tonewire_clap_scan *scan = tonewire_clap_scan_create();
    if (!scan) return NULL;

    char bundle[1024];
    bundle[0] = '\0';
    for (uint32_t i = 0; i < scan->count; i++) {
        if (strcmp(scan->entries[i].id, plugin_id) == 0) {
            copy_string(bundle, sizeof(bundle), scan->entries[i].path);
            break;
        }
    }
    tonewire_clap_scan_destroy(scan);
    char binary[1280];
    if (!bundle[0] || resolve_binary(bundle, binary, sizeof(binary)) != 0) return NULL;

    clap_insert *self = (clap_insert *)calloc(1, sizeof(clap_insert));
    if (!self) return NULL;

    self->sample_rate = sample_rate;
    self->max_frames = max_frames;
    self->is_instrument = as_instrument;

    self->library = dlopen(binary, RTLD_LOCAL | RTLD_LAZY);
    if (!self->library) {
        free(self);
        return NULL;
    }

    self->entry = (const clap_plugin_entry_t *)dlsym(self->library, "clap_entry");
    if (!self->entry || !clap_version_is_compatible(self->entry->clap_version) ||
        !self->entry->init || !self->entry->init(bundle)) {
        dlclose(self->library);
        free(self);
        return NULL;
    }

    self->host.clap_version = CLAP_VERSION;
    self->host.host_data = self;
    self->host.name = "Tonewire";
    self->host.vendor = "Tonewire";
    self->host.url = "";
    self->host.version = "1.0";
    self->host.get_extension = host_get_extension;
    self->host.request_restart = host_request_restart;
    self->host.request_process = host_request_process;
    self->host.request_callback = host_request_callback;

    const clap_plugin_factory_t *factory =
        (const clap_plugin_factory_t *)self->entry->get_factory(CLAP_PLUGIN_FACTORY_ID);
    if (!factory) {
        clap_insert_destroy(self);
        return NULL;
    }

    self->plugin = factory->create_plugin(factory, &self->host, plugin_id);
    if (!self->plugin || !self->plugin->init(self->plugin)) {
        clap_insert_destroy(self);
        return NULL;
    }

    if (!self->plugin->activate(self->plugin, sample_rate, 1, max_frames)) {
        clap_insert_destroy(self);
        return NULL;
    }
    self->active = 1;

    self->params = (const clap_plugin_params_t *)self->plugin->get_extension(self->plugin,
                                                                            CLAP_EXT_PARAMS);
    self->gui = (const clap_plugin_gui_t *)self->plugin->get_extension(self->plugin,
                                                                      CLAP_EXT_GUI);

    /* Pick the dialect from what the plugin says it takes, preferring its own choice. */
    const clap_plugin_note_ports_t *note_ports =
        (const clap_plugin_note_ports_t *)self->plugin->get_extension(self->plugin,
                                                                     CLAP_EXT_NOTE_PORTS);
    if (note_ports && note_ports->count && note_ports->count(self->plugin, true) > 0) {
        clap_note_port_info_t info;
        memset(&info, 0, sizeof(info));
        if (note_ports->get(self->plugin, 0, true, &info)) {
            const int takes_midi = (info.supported_dialects & CLAP_NOTE_DIALECT_MIDI) != 0;
            const int takes_clap = (info.supported_dialects & CLAP_NOTE_DIALECT_CLAP) != 0;
            self->midi_dialect =
                takes_midi && (!takes_clap || info.preferred_dialect == CLAP_NOTE_DIALECT_MIDI);
        }
    }

    if (resolve_output_buses(self) != 0) {
        clap_insert_destroy(self);
        return NULL;
    }

    tonewire_effect *effect = (tonewire_effect *)calloc(1, sizeof(tonewire_effect));
    if (!effect) {
        clap_insert_destroy(self);
        return NULL;
    }
    effect->state = self;
    effect->type = TONEWIRE_EFFECT_CLAP;
    effect->process = clap_insert_process;
    effect->set_param = clap_insert_set_param;
    effect->reset = clap_insert_reset;
    effect->destroy = clap_insert_destroy;
    effect->output_pairs = clap_insert_output_pairs;
    effect->process_multi = clap_insert_process_multi;
    return effect;
}

static void clap_create_on_main(void *ctx) {
    create_args *args = (create_args *)ctx;
    args->result = clap_create_locked(args->plugin_id, args->sample_rate,
                                      args->max_frames, args->as_instrument);
}

/* --- parameters ---------------------------------------------------- */

static clap_insert *insert_of(tonewire_effect *effect) {
    if (!effect || effect->type != TONEWIRE_EFFECT_CLAP) return NULL;
    return (clap_insert *)effect->state;
}

uint32_t tonewire_clap_param_count(tonewire_effect *effect) {
    clap_insert *self = insert_of(effect);
    if (!self || !self->params) return 0;
    return self->params->count(self->plugin);
}

int tonewire_clap_param_info(tonewire_effect *effect,
                           uint32_t index,
                           uint32_t *out_id,
                           char *name,
                           double *out_min,
                           double *out_max,
                           double *out_default) {
    clap_insert *self = insert_of(effect);
    if (!self || !self->params) return -1;

    clap_param_info_t info;
    memset(&info, 0, sizeof(info));
    if (!self->params->get_info(self->plugin, index, &info)) return -1;

    if (out_id) *out_id = info.id;
    if (name) copy_string(name, 64, info.name);
    if (out_min) *out_min = info.min_value;
    if (out_max) *out_max = info.max_value;
    if (out_default) *out_default = info.default_value;
    return 0;
}

int tonewire_clap_param_value(tonewire_effect *effect, uint32_t param_id, double *out_value) {
    clap_insert *self = insert_of(effect);
    if (!self || !self->params || !out_value) return -1;
    return self->params->get_value(self->plugin, (clap_id)param_id, out_value) ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* Editor                                                              */
/* ------------------------------------------------------------------ */

/*
 * Every call below runs on the platform main thread, because CLAP documents the whole
 * gui extension as [main-thread] and AppKit demands it besides. The little argument
 * structs exist only to carry parameters across that hop.
 */

static int gui_supports(clap_insert *self, int floating) {
    if (!self->gui || !self->gui->is_api_supported) return 0;
    return self->gui->is_api_supported(self->plugin, CLAP_WINDOW_API_COCOA, floating ? true : false);
}

typedef struct {
    clap_insert *self;
    const char *title;
    int result;
} gui_open_args;

static void gui_open_on_main(void *ctx) {
    gui_open_args *args = (gui_open_args *)ctx;
    clap_insert *self = args->self;
    args->result = -1;

    if (self->gui_open) {
        /* Already up: bring it forward rather than building a second one. */
        if (self->host_window) tonewire_window_show(self->host_window);
        else if (self->gui->show) self->gui->show(self->plugin);
        args->result = 0;
        return;
    }

    const int floating = gui_supports(self, 1);
    if (!floating && !gui_supports(self, 0)) return;

    if (!self->gui->create(self->plugin, CLAP_WINDOW_API_COCOA, floating ? true : false)) return;

    if (self->gui->suggest_title && args->title) {
        self->gui->suggest_title(self->plugin, args->title);
    }

    if (!floating) {
        /* Embedded: the plugin needs a view from us. Ask its preferred size first so the
         * window is right the first time rather than resized under the user. */
        uint32_t width = 640, height = 480;
        if (self->gui->get_size) self->gui->get_size(self->plugin, &width, &height);

        self->host_window = tonewire_window_create((int)width, (int)height, args->title);
        if (!self->host_window) {
            self->gui->destroy(self->plugin);
            return;
        }

        clap_window_t window;
        window.api = CLAP_WINDOW_API_COCOA;
        window.cocoa = tonewire_window_view(self->host_window);

        if (!self->gui->set_parent || !self->gui->set_parent(self->plugin, &window)) {
            tonewire_window_destroy(self->host_window);
            self->host_window = NULL;
            self->gui->destroy(self->plugin);
            return;
        }
        if (self->gui->set_size) self->gui->set_size(self->plugin, width, height);
    }

    if (self->gui->show) self->gui->show(self->plugin);
    if (self->host_window) tonewire_window_show(self->host_window);

    self->gui_open = 1;
    self->gui_floating = floating;
    args->result = 0;
}

int tonewire_clap_gui_open(tonewire_effect *effect, const char *title) {
    clap_insert *self = insert_of(effect);
    if (!self || !self->gui) return -1;

    gui_open_args args = {self, title, -1};
    tonewire_run_on_main(gui_open_on_main, &args);
    return args.result;
}

static void gui_close_on_main(void *ctx) {
    clap_insert *self = (clap_insert *)ctx;
    if (!self->gui_open) return;

    if (self->gui->hide) self->gui->hide(self->plugin);
    /* Destroy the plugin's side before our window: it is holding a view inside it. */
    if (self->gui->destroy) self->gui->destroy(self->plugin);

    if (self->host_window) {
        tonewire_window_destroy(self->host_window);
        self->host_window = NULL;
    }
    self->gui_open = 0;
    self->gui_floating = 0;
}

static void gui_close(clap_insert *self) {
    if (!self || !self->gui || !self->gui_open) return;
    tonewire_run_on_main(gui_close_on_main, self);
}

void tonewire_clap_gui_close(tonewire_effect *effect) {
    gui_close(insert_of(effect));
}

int tonewire_clap_gui_is_open(tonewire_effect *effect) {
    clap_insert *self = insert_of(effect);
    return (self && self->gui_open) ? 1 : 0;
}

typedef struct {
    clap_insert *self;
    int result;
} query_args;

static void gui_available_on_main(void *ctx) {
    query_args *args = (query_args *)ctx;
    args->result = (gui_supports(args->self, 1) || gui_supports(args->self, 0)) ? 1 : 0;
}

int tonewire_clap_gui_available(tonewire_effect *effect) {
    clap_insert *self = insert_of(effect);
    if (!self || !self->gui) return 0;

    /* is_api_supported is [main-thread] like the rest of the extension. A real plugin
     * pointed this out through the log extension; it is a query, but the plugin is
     * entitled to assume where it is being asked from. */
    query_args args = {self, 0};
    tonewire_run_on_main(gui_available_on_main, &args);
    return args.result;
}

/* ------------------------------------------------------------------ */
/* Notes                                                               */
/* ------------------------------------------------------------------ */

/*
 * Queue a note for the plugin to act on at the top of its next block.
 *
 * `time` is the offset within that block. The engine splits a block at every scheduled
 * event, so in practice notes land at offset zero of a chunk that begins exactly where
 * they were scheduled — the sample accuracy comes from the split, not from this field.
 */
static void queue_note(clap_insert *self, uint16_t type, int channel, int key, double velocity) {
    if (!self || self->pending_count >= TONEWIRE_CLAP_MAX_EVENTS) return;

    clap_event_note_t *event = &self->pending[self->pending_count++].note;
    memset(event, 0, sizeof(*event));
    event->header.size = sizeof(*event);
    event->header.time = 0;
    event->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    event->header.type = type;
    event->header.flags = 0;
    event->note_id = -1;
    event->port_index = 0;
    event->channel = (int16_t)channel;
    event->key = (int16_t)key;
    event->velocity = velocity;
}

/* Raw MIDI, for plugins that speak that dialect. */
static void queue_midi(clap_insert *self, unsigned char status, unsigned char d1, unsigned char d2) {
    if (!self || self->pending_count >= TONEWIRE_CLAP_MAX_EVENTS) return;

    clap_event_midi_t *event = &self->pending[self->pending_count++].midi;
    memset(event, 0, sizeof(*event));
    event->header.size = sizeof(*event);
    event->header.time = 0;
    event->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    event->header.type = CLAP_EVENT_MIDI;
    event->port_index = 0;
    event->data[0] = status;
    event->data[1] = d1;
    event->data[2] = d2;
}

void tonewire_clap_note_on(tonewire_effect *effect, int channel, int key, int velocity) {
    clap_insert *self = insert_of(effect);
    if (!self) return;
    if (key >= 0 && key < 128) self->held[key] = 1;
    if (self->midi_dialect) {
        queue_midi(self, (unsigned char)(0x90 | (channel & 0x0F)),
                   (unsigned char)key, (unsigned char)velocity);
    } else {
        queue_note(self, CLAP_EVENT_NOTE_ON, channel, key, (double)velocity / 127.0);
    }
}

void tonewire_clap_note_off(tonewire_effect *effect, int channel, int key) {
    clap_insert *self = insert_of(effect);
    if (!self) return;
    if (key >= 0 && key < 128) self->held[key] = 0;
    if (self->midi_dialect) {
        queue_midi(self, (unsigned char)(0x80 | (channel & 0x0F)), (unsigned char)key, 0);
    } else {
        queue_note(self, CLAP_EVENT_NOTE_OFF, channel, key, 0.0);
    }
}

/*
 * Release everything this instrument is holding.
 *
 * Explicit note-offs for the keys actually held, rather than a wildcard NOTE_CHOKE. The
 * spec offers choke and it looks like the obvious answer, but a real plugin ignored it
 * outright and left a chord ringing for ever — and a plugin is entitled to, since choke
 * means "abandon this voice", not "the player let go". Note-offs are what a player does
 * and what every instrument understands.
 */
void tonewire_clap_all_notes_off(tonewire_effect *effect, int channel) {
    clap_insert *self = insert_of(effect);
    if (!self) return;

    for (int key = 0; key < 128; key++) {
        if (!self->held[key]) continue;
        self->held[key] = 0;
        if (self->midi_dialect) {
            queue_midi(self, (unsigned char)(0x80 | (channel & 0x0F)), (unsigned char)key, 0);
        } else {
            queue_note(self, CLAP_EVENT_NOTE_OFF, channel, key, 0.0);
        }
    }
}

/*
 * Pitch bend, as a 14-bit MIDI value with 8192 at rest.
 *
 * A MIDI-dialect plugin gets the wheel message verbatim — which is why controllers are
 * forwarded too: the score sets the bend range with an RPN before it bends anything, and
 * without that a whole-step bend arrives against the plugin's ±2 default and sounds a
 * sixth of what was written.
 *
 * A CLAP-dialect plugin gets a note expression instead, in semitones, applied to every
 * note sounding on the channel. That is CLAP's own way of saying it, and it needs no
 * agreement about range at all.
 */
void tonewire_clap_pitch_bend(tonewire_effect *effect, int channel, int value) {
    clap_insert *self = insert_of(effect);
    if (!self) return;

    if (self->midi_dialect) {
        queue_midi(self, (unsigned char)(0xE0 | (channel & 0x0F)),
                   (unsigned char)(value & 0x7F), (unsigned char)((value >> 7) & 0x7F));
        return;
    }

    if (self->pending_count >= TONEWIRE_CLAP_MAX_EVENTS) return;
    clap_event_note_expression_t *event = &self->pending[self->pending_count++].expression;
    memset(event, 0, sizeof(*event));
    event->header.size = sizeof(*event);
    event->header.time = 0;
    event->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    event->header.type = CLAP_EVENT_NOTE_EXPRESSION;
    event->expression_id = CLAP_NOTE_EXPRESSION_TUNING;
    event->note_id = -1;
    event->port_index = -1;
    event->channel = (int16_t)channel;
    event->key = -1; /* every note on the channel, as a bend wheel does */
    /* The score's bend range, matching what it sets on the synth by RPN. */
    event->value = ((double)value - 8192.0) / 8191.0 * TONEWIRE_BEND_RANGE_SEMITONES;
}

/* A controller, forwarded only where the plugin speaks MIDI. CLAP has no generic
 * equivalent — a plugin's controls are its parameters, which are its own business. */
void tonewire_clap_control_change(tonewire_effect *effect, int channel, int controller, int value) {
    clap_insert *self = insert_of(effect);
    if (!self || !self->midi_dialect) return;
    queue_midi(self, (unsigned char)(0xB0 | (channel & 0x0F)),
               (unsigned char)controller, (unsigned char)value);
}

static void accepts_notes_on_main(void *ctx) {
    query_args *args = (query_args *)ctx;
    clap_insert *self = args->self;

    const clap_plugin_note_ports_t *ports =
        (const clap_plugin_note_ports_t *)self->plugin->get_extension(self->plugin,
                                                                     CLAP_EXT_NOTE_PORTS);
    args->result = (ports && ports->count && ports->count(self->plugin, true) > 0) ? 1 : 0;
}

/* 1 if this plugin accepts notes at all — i.e. can be used as an instrument. */
/* What the plugin calls output bus `index`, or NULL where it did not say. */
const char *tonewire_clap_output_name(tonewire_effect *effect, int index) {
    clap_insert *self = insert_of(effect);
    if (!self || index < 0 || index >= self->out_pairs) return NULL;
    return self->out_name[index][0] ? self->out_name[index] : NULL;
}

int tonewire_clap_accepts_notes(tonewire_effect *effect) {
    clap_insert *self = insert_of(effect);
    if (!self || !self->plugin) return 0;

    /* clap_plugin_note_ports.count is [main-thread]; same lesson as the GUI query. */
    query_args args = {self, 0};
    tonewire_run_on_main(accepts_notes_on_main, &args);
    return args.result;
}

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

/*
 * A plugin's own settings, as an opaque blob it hands us and later takes back.
 *
 * The host is not meant to understand any of it — which is the point. Remembering only
 * *which* plugin was in a slot brings it back at its factory default, losing whatever
 * the user actually dialled up, and for an instrument that is most of what they chose.
 *
 * Both directions are [main-thread] like the rest of the plugin's lifecycle.
 */

typedef struct {
    unsigned char *data;
    uint64_t size;
    uint64_t capacity;
    int failed;
} state_buffer;

static int64_t CLAP_ABI state_write(const clap_ostream_t *stream, const void *chunk, uint64_t size) {
    state_buffer *buffer = (state_buffer *)stream->ctx;
    if (buffer->failed) return -1;

    if (buffer->size + size > buffer->capacity) {
        uint64_t wanted = (buffer->capacity ? buffer->capacity : 4096);
        while (wanted < buffer->size + size) wanted *= 2;
        unsigned char *grown = (unsigned char *)realloc(buffer->data, (size_t)wanted);
        if (!grown) {
            buffer->failed = 1;
            return -1;
        }
        buffer->data = grown;
        buffer->capacity = wanted;
    }
    memcpy(buffer->data + buffer->size, chunk, (size_t)size);
    buffer->size += size;
    return (int64_t)size;
}

typedef struct {
    const unsigned char *data;
    uint64_t size;
    uint64_t offset;
} state_reader;

static int64_t CLAP_ABI state_read(const clap_istream_t *stream, void *chunk, uint64_t size) {
    state_reader *reader = (state_reader *)stream->ctx;
    uint64_t left = reader->size - reader->offset;
    if (size > left) size = left;
    if (size > 0) {
        memcpy(chunk, reader->data + reader->offset, (size_t)size);
        reader->offset += size;
    }
    return (int64_t)size;
}

static const clap_plugin_state_t *state_ext_of(clap_insert *self) {
    if (!self || !self->plugin) return NULL;
    return (const clap_plugin_state_t *)self->plugin->get_extension(self->plugin, CLAP_EXT_STATE);
}

typedef struct {
    clap_insert *self;
    unsigned char *out;
    uint32_t capacity;
    int written; /* bytes, or -1 */
} save_args;

static void state_save_on_main(void *ctx) {
    save_args *args = (save_args *)ctx;
    args->written = -1;

    const clap_plugin_state_t *ext = state_ext_of(args->self);
    if (!ext || !ext->save) return;

    state_buffer buffer = {NULL, 0, 0, 0};
    clap_ostream_t stream = {&buffer, state_write};
    const bool ok = ext->save(args->self->plugin, &stream);

    if (ok && !buffer.failed && buffer.size <= args->capacity) {
        memcpy(args->out, buffer.data, (size_t)buffer.size);
        args->written = (int)buffer.size;
    } else if (ok && !buffer.failed) {
        /* Report how much room would have been needed, so the caller can retry. */
        args->written = -(int)buffer.size;
    }
    free(buffer.data);
}

/*
 * Copy the plugin's state into `out`. Returns the number of bytes written, 0 if the
 * plugin has no state to give, or a negative number whose magnitude is the size needed
 * when `capacity` was too small.
 */
int tonewire_clap_state_save(tonewire_effect *effect, unsigned char *out, uint32_t capacity) {
    clap_insert *self = insert_of(effect);
    if (!self || !out) return 0;

    save_args args = {self, out, capacity, -1};
    tonewire_run_on_main(state_save_on_main, &args);

    /* -1 is the sentinel for "no state extension, or the plugin declined"; any other
     * negative value is the size it would have needed. */
    return args.written == -1 ? 0 : args.written;
}

typedef struct {
    clap_insert *self;
    const unsigned char *data;
    uint32_t size;
    int ok;
} load_args;

static void state_load_on_main(void *ctx) {
    load_args *args = (load_args *)ctx;
    args->ok = 0;

    const clap_plugin_state_t *ext = state_ext_of(args->self);
    if (!ext || !ext->load) return;

    state_reader reader = {args->data, args->size, 0};
    clap_istream_t stream = {&reader, state_read};
    args->ok = ext->load(args->self->plugin, &stream) ? 1 : 0;
}

/* Restore state previously produced by [tonewire_clap_state_save]. 0 on success. */
int tonewire_clap_state_load(tonewire_effect *effect, const unsigned char *data, uint32_t size) {
    clap_insert *self = insert_of(effect);
    if (!self || !data || size == 0) return -1;

    load_args args = {self, data, size, 0};
    tonewire_run_on_main(state_load_on_main, &args);
    return args.ok ? 0 : -1;
}
