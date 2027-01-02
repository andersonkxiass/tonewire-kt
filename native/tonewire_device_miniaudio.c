// SPDX-License-Identifier: MIT
/*
 * The desktop output device, on miniaudio: CoreAudio on macOS, WASAPI on Windows,
 * PulseAudio/ALSA on Linux, from one file.
 *
 * miniaudio hands the callback interleaved frames; the engine mixes planar. So each block
 * is rendered into two scratch channels and interleaved on the way out, in pieces of at
 * most `max_frames`, which is what the engine's own scratch buffers are sized for.
 */

/* Strict C11 hides clock_gettime on Linux unless POSIX is asked for, before any header.
 * Linux only: on macOS the same define would hide what is not POSIX. */
#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MA_NO_WAV
#define MA_NO_FLAC
#define MA_NO_MP3
#ifdef __APPLE__
/* Link the frameworks rather than dlopen them at runtime: the library already links
 * CoreAudio and AudioToolbox, and a symbol that fails to bind should fail at load. */
#define MA_NO_RUNTIME_LINKING
#endif
#include <time.h>
#include "vendor/miniaudio/miniaudio.h"

#include "tonewire_device.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

/*
 * A device can die under a running stream. Headphones pulled from a Mac's jack take
 * their CoreAudio device with them; macOS moves the default output to the speakers, and
 * miniaudio follows - except when the switch races the dying device, and the audio unit
 * is left "started" with nothing ever calling back. Nothing reports it: the clock the
 * engine keeps (frames rendered) simply stops, and every play after is a no-op on an
 * engine that believes it is running.
 *
 * So the device watches itself. A watchdog thread checks that the callback is still
 * being called while the stream is wanted, and when it has not been for STALL_MS - or
 * miniaudio said it stopped on its own - closes the device and opens the default output
 * again. Done off the audio thread, since miniaudio forbids starting or tearing down a
 * device from its own callbacks. This is the desktop's version of what the Oboe device
 * does on ErrorDisconnected.
 */
#define WATCH_MS 100
#define STALL_MS 800
#define RETRY_MS 1000

struct tonewire_device {
    ma_device device;
    ma_device_config config;
    tonewire_device_render_fn render;
    void *user;
    int max_frames;
    float *left;
    float *right;

    ma_mutex lock;              /* the ma_device against the watchdog's reopening */
    ma_thread watchdog;
    int watchdog_running;
    atomic_int quit;
    atomic_int wanted;          /* started and not stopped since */
    atomic_int lost;            /* miniaudio stopped it without being asked */
    atomic_uint_fast64_t calls; /* callbacks so far: the watchdog's pulse */
    atomic_int stalled;         /* tests: the callback returns without rendering */
    atomic_int recoveries;
    int initialised;
    double sample_rate;
    /* How the render keeps up: blocks that took longer than the audio they made (each a
     * gap the listener hears as a click), and the worst block's time over its deadline,
     * in thousandths. */
    atomic_uint_fast64_t late_blocks;
    atomic_int peak_load;
};

static double now_seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static void data_callback(ma_device *ma, void *output, const void *input, ma_uint32 frame_count) {
    (void)input;
    tonewire_device *d = (tonewire_device *)ma->pUserData;
    float *out = (float *)output;
    if (atomic_load_explicit(&d->stalled, memory_order_relaxed)) {
        for (ma_uint32 i = 0; i < frame_count * 2; i++) out[i] = 0.0f;
        return;
    }
    atomic_fetch_add_explicit(&d->calls, 1, memory_order_relaxed);
    const double started = now_seconds();
    ma_uint32 done = 0;
    while (done < frame_count) {
        int frames = (int)(frame_count - done);
        if (frames > d->max_frames) frames = d->max_frames;
        d->render(d->user, d->left, d->right, frames);
        float *dst = out + (size_t)done * 2;
        for (int i = 0; i < frames; i++) {
            dst[i * 2] = d->left[i];
            dst[i * 2 + 1] = d->right[i];
        }
        done += (ma_uint32)frames;
    }
    const double took = now_seconds() - started;
    const double deadline = (double)frame_count / d->sample_rate;
    const int load = (int)(took / deadline * 1000.0);
    if (load > atomic_load_explicit(&d->peak_load, memory_order_relaxed))
        atomic_store_explicit(&d->peak_load, load, memory_order_relaxed);
    if (took > deadline) atomic_fetch_add_explicit(&d->late_blocks, 1, memory_order_relaxed);
}

static void notification_callback(const ma_device_notification *note) {
    tonewire_device *d = (tonewire_device *)note->pDevice->pUserData;
    /* A stop asked for clears `wanted` first, so this is one nobody asked for. */
    if (note->type == ma_device_notification_type_stopped && atomic_load(&d->wanted)) {
        atomic_store(&d->lost, 1);
    }
}

/* Under d->lock. */
static int open_output(tonewire_device *d) {
    if (ma_device_init(NULL, &d->config, &d->device) != MA_SUCCESS) {
        d->initialised = 0;
        return -1;
    }
    d->initialised = 1;
    return 0;
}

/* Under d->lock: the output as it was wanted, on whatever the default is now. */
static int reopen_output(tonewire_device *d) {
    if (d->initialised) {
        ma_device_uninit(&d->device);
        d->initialised = 0;
    }
    atomic_store(&d->stalled, 0);
    atomic_store(&d->lost, 0);
    if (open_output(d) != 0) return -1;
    if (ma_device_start(&d->device) != MA_SUCCESS) return -1;
    return 0;
}

static ma_thread_result MA_THREADCALL watch(void *arg) {
    tonewire_device *d = (tonewire_device *)arg;
    uint_fast64_t seen = atomic_load(&d->calls);
    int quiet_ms = 0;
    while (!atomic_load(&d->quit)) {
        ma_sleep(WATCH_MS);
        if (!atomic_load(&d->wanted)) {
            quiet_ms = 0;
            seen = atomic_load(&d->calls);
            continue;
        }
        uint_fast64_t now = atomic_load(&d->calls);
        quiet_ms = now == seen ? quiet_ms + WATCH_MS : 0;
        seen = now;
        if (quiet_ms < STALL_MS && !atomic_load(&d->lost)) continue;

        ma_mutex_lock(&d->lock);
        int ok = atomic_load(&d->wanted) ? reopen_output(d) == 0 : 1;
        ma_mutex_unlock(&d->lock);
        if (ok) {
            atomic_fetch_add(&d->recoveries, 1);
            fprintf(stderr, "tonewire: the output stopped while playing; reopened on the default device\n");
            quiet_ms = 0;
            seen = atomic_load(&d->calls);
        } else {
            /* Nothing to play into yet (the default is changing): try again shortly. */
            fprintf(stderr, "tonewire: the output stopped while playing and could not be reopened yet\n");
            quiet_ms = STALL_MS - RETRY_MS;
        }
    }
    return (ma_thread_result)0;
}

tonewire_device *tonewire_device_open(double sample_rate, int max_frames,
                                      tonewire_device_render_fn render, void *user) {
    if (!render || max_frames <= 0 || sample_rate <= 0.0) return NULL;
    tonewire_device *d = (tonewire_device *)calloc(1, sizeof(tonewire_device));
    if (!d) return NULL;
    d->render = render;
    d->user = user;
    d->max_frames = max_frames;
    d->left = (float *)calloc((size_t)max_frames, sizeof(float));
    d->right = (float *)calloc((size_t)max_frames, sizeof(float));
    if (!d->left || !d->right || ma_mutex_init(&d->lock) != MA_SUCCESS) {
        free(d->left);
        free(d->right);
        free(d);
        return NULL;
    }

    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = (ma_uint32)sample_rate;
    d->sample_rate = sample_rate;
    config.dataCallback = data_callback;
    config.notificationCallback = notification_callback;
    config.pUserData = d;
    /* Low latency is miniaudio's default profile; said here so it is a decision. Its
     * 10 ms period, though, left no room: a band with two amp captures and two sampled
     * guitars rendered a block in 105% of its time now and then, and each such block is a
     * click. Playback schedules ahead, so a 20 ms period costs nothing that is heard and
     * gives every block twice the room. (Live input has its own device, kept short.) */
    config.performanceProfile = ma_performance_profile_low_latency;
    config.periodSizeInMilliseconds = 20;
    /* Output only: nothing is read back, so there is nothing to clip or pre-silence. */
    config.noPreSilencedOutputBuffer = MA_TRUE;
    config.noClip = MA_TRUE;
    d->config = config;

    if (open_output(d) != 0) {
        ma_mutex_uninit(&d->lock);
        free(d->left);
        free(d->right);
        free(d);
        return NULL;
    }
    if (ma_thread_create(&d->watchdog, ma_thread_priority_default, 0, watch, d, NULL) == MA_SUCCESS) {
        d->watchdog_running = 1;
    }
    return d;
}

int tonewire_device_start(tonewire_device *d) {
    if (!d) return -1;
    ma_mutex_lock(&d->lock);
    int ok;
    if (!d->initialised) {
        /* The last reopening failed: this start is another try. */
        atomic_store(&d->wanted, 1);
        ok = reopen_output(d) == 0;
    } else {
        atomic_store(&d->wanted, 1);
        ok = ma_device_start(&d->device) == MA_SUCCESS;
    }
    if (!ok) atomic_store(&d->wanted, 0);
    ma_mutex_unlock(&d->lock);
    return ok ? 0 : -1;
}

void tonewire_device_stop(tonewire_device *d) {
    /* Synchronous: returns once the callback has stopped being called. */
    if (!d) return;
    atomic_store(&d->wanted, 0);
    ma_mutex_lock(&d->lock);
    if (d->initialised) ma_device_stop(&d->device);
    ma_mutex_unlock(&d->lock);
}

/* miniaudio has no measured figure to offer; the engine's estimate stands. */
double tonewire_device_latency_ms(tonewire_device *d) {
    (void)d;
    return -1.0;
}

int tonewire_device_recoveries(tonewire_device *d) {
    return d ? atomic_load(&d->recoveries) : 0;
}

int64_t tonewire_device_late_blocks(tonewire_device *d) {
    return d ? (int64_t)atomic_load(&d->late_blocks) : 0;
}

int tonewire_device_peak_load(tonewire_device *d, int reset) {
    if (!d) return 0;
    return reset ? atomic_exchange(&d->peak_load, 0) : atomic_load(&d->peak_load);
}

void tonewire_device_test_stall(tonewire_device *d) {
    if (d) atomic_store(&d->stalled, 1);
}

void tonewire_device_close(tonewire_device *d) {
    if (!d) return;
    atomic_store(&d->wanted, 0);
    atomic_store(&d->quit, 1);
    if (d->watchdog_running) ma_thread_wait(&d->watchdog);
    ma_mutex_lock(&d->lock);
    if (d->initialised && ma_device_get_state(&d->device) != ma_device_state_uninitialized) {
        ma_device_uninit(&d->device);
    }
    d->initialised = 0;
    ma_mutex_unlock(&d->lock);
    ma_mutex_uninit(&d->lock);
    free(d->left);
    free(d->right);
    free(d);
}
