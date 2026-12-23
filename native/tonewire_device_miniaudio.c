// SPDX-License-Identifier: MIT
/*
 * The desktop output device, on miniaudio: CoreAudio on macOS, WASAPI on Windows,
 * PulseAudio/ALSA on Linux, from one file.
 *
 * miniaudio hands the callback interleaved frames; the engine mixes planar. So each block
 * is rendered into two scratch channels and interleaved on the way out, in pieces of at
 * most `max_frames`, which is what the engine's own scratch buffers are sized for.
 */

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
#include "vendor/miniaudio/miniaudio.h"

#include "tonewire_device.h"

#include <stdlib.h>

struct tonewire_device {
    ma_device device;
    tonewire_device_render_fn render;
    void *user;
    int max_frames;
    float *left;
    float *right;
};

static void data_callback(ma_device *ma, void *output, const void *input, ma_uint32 frame_count) {
    (void)input;
    tonewire_device *d = (tonewire_device *)ma->pUserData;
    float *out = (float *)output;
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
    if (!d->left || !d->right) {
        tonewire_device_close(d);
        return NULL;
    }

    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = (ma_uint32)sample_rate;
    config.dataCallback = data_callback;
    config.pUserData = d;
    /* Low latency is miniaudio's default profile; said here so it is a decision. */
    config.performanceProfile = ma_performance_profile_low_latency;
    /* Output only: nothing is read back, so there is nothing to clip or pre-silence. */
    config.noPreSilencedOutputBuffer = MA_TRUE;
    config.noClip = MA_TRUE;

    if (ma_device_init(NULL, &config, &d->device) != MA_SUCCESS) {
        free(d->left);
        free(d->right);
        free(d);
        return NULL;
    }
    return d;
}

int tonewire_device_start(tonewire_device *d) {
    if (!d) return -1;
    return ma_device_start(&d->device) == MA_SUCCESS ? 0 : -1;
}

void tonewire_device_stop(tonewire_device *d) {
    /* Synchronous: returns once the callback has stopped being called. */
    if (d) ma_device_stop(&d->device);
}

/* miniaudio has no measured figure to offer; the engine's estimate stands. */
double tonewire_device_latency_ms(tonewire_device *d) {
    (void)d;
    return -1.0;
}

void tonewire_device_close(tonewire_device *d) {
    if (!d) return;
    if (ma_device_get_state(&d->device) != ma_device_state_uninitialized) {
        ma_device_uninit(&d->device);
    }
    free(d->left);
    free(d->right);
    free(d);
}
