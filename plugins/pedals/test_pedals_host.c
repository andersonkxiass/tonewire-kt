// SPDX-License-Identifier: MIT
/*
 * Loads "Tonewire Pedals.clap" the way a host does - dlopen, entry, factory, create,
 * activate, process with events, save and load state - and checks what comes out.
 *
 * Run by test-pedals-clap-macos.sh after a build. Exits non-zero on the first failure.
 */

#include <clap/clap.h>

#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RATE 48000.0
#define BLOCK 256

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } else { printf("ok: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- A host that offers nothing ---- */
static const void *CLAP_ABI host_get_extension(const clap_host_t *h, const char *id) { (void)h; (void)id; return NULL; }
static void CLAP_ABI host_request(const clap_host_t *h) { (void)h; }
static const clap_host_t host = {
    .clap_version = CLAP_VERSION_INIT, .host_data = NULL, .name = "tonewire-test", .vendor = "tonewire",
    .url = "", .version = "1", .get_extension = host_get_extension,
    .request_restart = host_request, .request_process = host_request, .request_callback = host_request,
};

/* ---- Event lists ---- */
typedef struct { clap_event_param_value_t events[8]; uint32_t count; } event_list;
static uint32_t CLAP_ABI list_size(const clap_input_events_t *l) { return ((event_list *)l->ctx)->count; }
static const clap_event_header_t *CLAP_ABI list_get(const clap_input_events_t *l, uint32_t i) {
    return &((event_list *)l->ctx)->events[i].header;
}
static bool CLAP_ABI out_push(const clap_output_events_t *l, const clap_event_header_t *e) { (void)l; (void)e; return true; }
static void add_param(event_list *l, uint32_t time, clap_id id, double value) {
    clap_event_param_value_t *e = &l->events[l->count++];
    memset(e, 0, sizeof *e);
    e->header.size = sizeof *e;
    e->header.time = time;
    e->header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    e->header.type = CLAP_EVENT_PARAM_VALUE;
    e->param_id = id;
    e->note_id = -1; e->port_index = -1; e->channel = -1; e->key = -1;
    e->value = value;
}

/* ---- A memory stream ---- */
typedef struct { unsigned char data[1024]; uint64_t size, pos; } blob;
static int64_t CLAP_ABI blob_write(const clap_ostream_t *s, const void *buf, uint64_t n) {
    blob *b = (blob *)s->ctx;
    if (b->size + n > sizeof b->data) return -1;
    memcpy(b->data + b->size, buf, n);
    b->size += n;
    return (int64_t)n;
}
static int64_t CLAP_ABI blob_read(const clap_istream_t *s, void *buf, uint64_t n) {
    blob *b = (blob *)s->ctx;
    if (n > b->size - b->pos) n = b->size - b->pos;
    memcpy(buf, b->data + b->pos, n);
    b->pos += n;
    return (int64_t)n;
}

/* Runs `frames` of `in` through the plugin in blocks; `events` go with the first block. */
static void run(const clap_plugin_t *p, const float *in, float *out, int frames, event_list *events) {
    static float il[BLOCK], ir[BLOCK], ol[BLOCK], or_[BLOCK];
    event_list empty = {0};
    for (int at = 0; at < frames; at += BLOCK) {
        const int n = frames - at < BLOCK ? frames - at : BLOCK;
        for (int i = 0; i < n; i++) il[i] = ir[i] = in[at + i];
        float *ins[2] = {il, ir}, *outs[2] = {ol, or_};
        clap_audio_buffer_t ain = {.data32 = ins, .channel_count = 2};
        clap_audio_buffer_t aout = {.data32 = outs, .channel_count = 2};
        event_list *list = at == 0 && events ? events : &empty;
        clap_input_events_t ev = {.ctx = list, .size = list_size, .get = list_get};
        clap_output_events_t oev = {.ctx = NULL, .try_push = out_push};
        clap_process_t proc = {
            .steady_time = at, .frames_count = (uint32_t)n, .transport = NULL,
            .audio_inputs = &ain, .audio_outputs = &aout, .audio_inputs_count = 1, .audio_outputs_count = 1,
            .in_events = &ev, .out_events = &oev,
        };
        p->process(p, &proc);
        for (int i = 0; i < n; i++) out[at + i] = ol[i];
    }
}

static double rms(const float *x, int from, int to) {
    double s = 0;
    for (int i = from; i < to; i++) s += (double)x[i] * x[i];
    return sqrt(s / (to - from));
}

static const clap_plugin_t *open_plugin(const clap_plugin_factory_t *f, const char *id) {
    const clap_plugin_t *p = f->create_plugin(f, &host, id);
    if (!p || !p->init(p) || !p->activate(p, RATE, 1, BLOCK) || !p->start_processing(p)) return NULL;
    return p;
}

static void close_plugin(const clap_plugin_t *p) {
    p->stop_processing(p);
    p->deactivate(p);
    p->destroy(p);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <path to .clap bundle>\n", argv[0]); return 2; }
    /* The executable's name is a build detail (CFBundleExecutable); this host knows it. */
    char path[2048];
    snprintf(path, sizeof path, "%s/Contents/MacOS/TonewirePedals", argv[1]);
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) { printf("FAIL: dlopen %s: %s\n", path, dlerror()); return 1; }
    const clap_plugin_entry_t *entry = (const clap_plugin_entry_t *)dlsym(lib, "clap_entry");
    CHECK(entry && entry->init(argv[1]), "entry found and initialised");
    if (!entry) return 1;
    const clap_plugin_factory_t *f = (const clap_plugin_factory_t *)entry->get_factory(CLAP_PLUGIN_FACTORY_ID);
    CHECK(f && f->get_plugin_count(f) == 2, "factory offers two plugins");

    enum { N = 48000 };
    static float sine[N], out[N], out2[N];
    for (int i = 0; i < N; i++) sine[i] = 0.1f * sinf(2.0f * (float)M_PI * 220.0f * i / (float)RATE);

    /* Drive */
    const clap_plugin_t *drive = open_plugin(f, "io.github.andersonkxiass.tonewire.drive");
    CHECK(drive != NULL, "drive created and activated");
    if (drive) {
        const clap_plugin_params_t *params = drive->get_extension(drive, CLAP_EXT_PARAMS);
        CHECK(params && params->count(drive) == 3, "drive has three parameters");
        char text[64];
        params->value_to_text(drive, 0, 0.5, text, sizeof text);
        CHECK(strcmp(text, "50%") == 0, "drive shows its value as a percentage (%s)", text);

        run(drive, sine, out, N, NULL);
        const double soft = rms(out, N / 2, N);
        int finite = 1;
        for (int i = 0; i < N; i++) finite &= isfinite(out[i]) && fabsf(out[i]) < 4.f;
        CHECK(finite, "drive output is finite and bounded");

        event_list ev = {0};
        add_param(&ev, 0, 0, 1.0);   /* Drive full */
        add_param(&ev, 0, 2, 0.2);   /* Level down */
        run(drive, sine, out2, N, &ev);
        const double changed = rms(out2, N / 2, N);
        CHECK(fabs(changed - soft) > 0.01, "a parameter event changes the sound (rms %.4f -> %.4f)", soft, changed);
        double v = 0;
        params->get_value(drive, 2, &v);
        CHECK(fabs(v - 0.2) < 1e-9, "the host reads back the value it sent");

        const clap_plugin_state_t *state = drive->get_extension(drive, CLAP_EXT_STATE);
        blob b = {0};
        clap_ostream_t os = {.ctx = &b, .write = blob_write};
        CHECK(state && state->save(drive, &os), "drive saves its state (%llu bytes)", (unsigned long long)b.size);
        close_plugin(drive);

        const clap_plugin_t *again = open_plugin(f, "io.github.andersonkxiass.tonewire.drive");
        const clap_plugin_state_t *state2 = again->get_extension(again, CLAP_EXT_STATE);
        clap_istream_t is = {.ctx = &b, .read = blob_read};
        CHECK(state2->load(again, &is), "a new instance loads it");
        const clap_plugin_params_t *params2 = again->get_extension(again, CLAP_EXT_PARAMS);
        params2->get_value(again, 0, &v);
        CHECK(fabs(v - 1.0) < 1e-9, "and has the drive that was saved");
        run(again, sine, out, N, NULL);
        CHECK(fabs(rms(out, N / 2, N) - changed) < 0.002, "and sounds the same");
        close_plugin(again);
    }

    /* Gate */
    const clap_plugin_t *gate = open_plugin(f, "io.github.andersonkxiass.tonewire.gate");
    CHECK(gate != NULL, "gate created and activated");
    if (gate) {
        static float hiss[N];
        srand(1);
        for (int i = 0; i < N; i++) hiss[i] = (i < N / 4 ? sine[i] * 3 : 0) + 0.0003f * ((float)rand() / (float)RAND_MAX * 2 - 1);
        event_list ev = {0};
        add_param(&ev, 0, 0, -50.0);
        run(gate, hiss, out, N, &ev);
        CHECK(fabs(rms(out, 2000, N / 4) - rms(hiss, 2000, N / 4)) < 0.01, "gate lets the note through");
        CHECK(rms(out, N * 3 / 4, N) < rms(hiss, N * 3 / 4, N) / 100, "gate silences the hiss after it");
        close_plugin(gate);
    }

    entry->deinit();
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
