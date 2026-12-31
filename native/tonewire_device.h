// SPDX-License-Identifier: MIT
#ifndef TONEWIRE_DEVICE_H
#define TONEWIRE_DEVICE_H

#include <stdint.h>

/*
 * The output device: the one part of the engine that is different on every platform.
 *
 * It owns a real-time thread and calls `render` on it for planar stereo float blocks of at
 * most `max_frames`. Everything else - the event queue, the mixer, the inserts - is the
 * engine's and is the same everywhere. One implementation is linked per build:
 * tonewire_device_miniaudio.c on the desktop.
 */

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*tonewire_device_render_fn)(void *user, float *left, float *right, int frames);

typedef struct tonewire_device tonewire_device;

/* Opens the default output at `sample_rate` (converted to the hardware's if they differ).
 * Nothing renders until tonewire_device_start. NULL when there is no device. */
tonewire_device *tonewire_device_open(double sample_rate, int max_frames,
                                      tonewire_device_render_fn render, void *user);
int tonewire_device_start(tonewire_device *device);
/* Returns with the render thread no longer inside `render`. */
void tonewire_device_stop(tonewire_device *device);
void tonewire_device_close(tonewire_device *device);
/* What the platform says the output latency is, in milliseconds, or a negative number
 * when it will not say; the engine then estimates from the block size. */
double tonewire_device_latency_ms(tonewire_device *device);
/* How many times the output was lost while running and opened again on the default
 * device (headphones unplugged, a USB interface pulled). */
int tonewire_device_recoveries(tonewire_device *device);

/* Blocks whose render took longer than the audio they held: each one a click. */
int64_t tonewire_device_late_blocks(tonewire_device *device);
/* The worst block's render time over its deadline, in thousandths; [reset] starts again. */
int tonewire_device_peak_load(tonewire_device *device, int reset);
/* Tests only: the render thread stops being called, as a device that died under a
 * running stream does, until the device notices and opens the output again. */
void tonewire_device_test_stall(tonewire_device *device);

#ifdef __cplusplus
}
#endif

#endif
