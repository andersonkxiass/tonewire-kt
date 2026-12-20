// SPDX-License-Identifier: MIT
/*
 * tonewire_live — an instrument plugged into an audio interface, heard live.
 *
 * The playback engine in tonewire_audio.c only ever *produces* sound. This is the other
 * direction: a guitar comes in on one channel of some device, is turned into a stereo
 * signal and goes straight back out, with nothing but arithmetic in between. The same
 * rule holds as for playback - the render callback is C on CoreAudio's thread and never
 * enters the JVM; Kotlin only opens, sets a gain, reads a meter and drains the tap.
 *
 * Two shapes of connection, because people plug in two ways:
 *  - In and out on the same device (an interface with headphones on it). One AUHAL
 *    does both sides, so the input is pulled inside the output callback and the only
 *    latency is the device's own.
 *  - In on one device, out on another (an interface for the guitar, the Mac's speakers
 *    or headphone jack for listening). Two units with a ring between them; the output
 *    unit resamples if the two clocks are set to different rates. This is the case
 *    that otherwise sends people to Audio MIDI Setup to build an aggregate device.
 *
 * Built into libtonewire.dylib; see build-tonewire-macos.sh.
 */
#ifndef TONEWIRE_LIVE_H
#define TONEWIRE_LIVE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Devices ------------------------------------------------------------------- */

/* Writes up to `capacity` device ids and returns how many devices exist. */
int tonewire_live_list_devices(uint32_t *ids, int capacity);

enum {
    TONEWIRE_LIVE_DEFAULT_INPUT = 1 << 0,
    TONEWIRE_LIVE_DEFAULT_OUTPUT = 1 << 1,
    TONEWIRE_LIVE_ALIVE = 1 << 2
};

/*
 * One device's description. `transport` is CoreAudio's four-char code ('usb ', 'bltn',
 * 'blue', 'grup' (aggregate), 'virt', ...). `flags` is a mask of the values above. Returns 0, or -1
 * if the device has gone.
 */
int tonewire_live_device_info(uint32_t id, char *name, int name_capacity,
                            int *input_channels, int *output_channels,
                            double *sample_rate, uint32_t *transport, int *flags);

/*
 * Bumped whenever a device appears, disappears or a system default changes. Polling
 * this is how the UI learns an interface was plugged in, without a callback into the
 * JVM from CoreAudio's notification thread.
 */
int tonewire_live_devices_generation(void);

/* ---- Microphone permission --------------------------------------------------- */

/* AVAuthorizationStatus: 0 not asked, 1 restricted, 2 denied, 3 granted. */
int tonewire_live_mic_permission(void);

/* Shows the system prompt when not yet asked. Asynchronous; poll the status. */
void tonewire_live_request_mic_permission(void);

/* ---- The live stream --------------------------------------------------------- */

typedef struct tonewire_live tonewire_live;

/* Where open() gave up, so the UI can say something better than "error". */
enum {
    TONEWIRE_LIVE_OK = 0,
    TONEWIRE_LIVE_ERR_COMPONENT = 1,
    TONEWIRE_LIVE_ERR_ENABLE_IO = 2,
    TONEWIRE_LIVE_ERR_DEVICE = 3,
    TONEWIRE_LIVE_ERR_FORMAT = 4,
    TONEWIRE_LIVE_ERR_CALLBACK = 5,
    TONEWIRE_LIVE_ERR_INIT = 6,
    TONEWIRE_LIVE_ERR_START = 7,
    TONEWIRE_LIVE_ERR_ALLOC = 8,
    TONEWIRE_LIVE_ERR_CHANNEL = 9
};

/*
 * Opens and starts a stream. `input_channel` is 0-based on the input device.
 * `buffer_frames` is asked of both devices (0 leaves them as they are);
 * `sample_rate` likewise (0 keeps the input device's rate); a rate is a system-wide
 * device setting, so close() restores the one it changed. On failure returns NULL and
 * fills `stage` with one of the codes above and `status` with CoreAudio's OSStatus.
 * Monitoring starts off: sound reaches the meters and the tap, not the speakers, until
 * set_monitor(1) - a built-in microphone next to built-in speakers howls.
 */
tonewire_live *tonewire_live_open(uint32_t input_device, int input_channel,
                              uint32_t output_device, int buffer_frames,
                              double sample_rate, int *stage, int *status);

void tonewire_live_close(tonewire_live *live);

void tonewire_live_set_input_gain(tonewire_live *live, float linear);
void tonewire_live_set_output_gain(tonewire_live *live, float linear);
void tonewire_live_set_monitor(tonewire_live *live, int on);
/* Changes which input channel is heard, without reopening. Ignored if out of range. */
void tonewire_live_set_input_channel(tonewire_live *live, int channel);

/* Nonzero: take the selected channel and the next as a stereo pair (left, right) and
 * play it as one - an amp modeler's processed output, often on its USB 1/2. The
 * mono amp/cab chain, when active, gets the pair summed. Ignored on the last channel. */
void tonewire_live_set_input_stereo(tonewire_live *live, int stereo);

/* Nonzero when two devices run as one private aggregate device (one clock, no ring):
 * open() tries that first and falls back to two units and a ring. */
int tonewire_live_uses_aggregate(tonewire_live *live);

/* The deepest gain reduction the output limiter applied since the last call, in dB (0
 * when it did not act). The limiter holds the output under -1 dBFS, so the output gain
 * can go above unity without clipping. */
float tonewire_live_limiting_db(tonewire_live *live);

/* Peak since the last read, as a linear amplitude; reading resets it. */
float tonewire_live_input_peak(tonewire_live *live);
float tonewire_live_output_peak(tonewire_live *live);
/* Blocks whose raw input touched full scale since the stream opened. */
int tonewire_live_clips(tonewire_live *live);
/* Blocks the output could not fill, or the ring had to drop. */
int tonewire_live_xruns(tonewire_live *live);

double tonewire_live_sample_rate(tonewire_live *live);
int tonewire_live_buffer_frames(tonewire_live *live);
/* Guitar-in to ear, from what the devices report about themselves. */
double tonewire_live_latency_ms(tonewire_live *live);
/* 1 while both devices are still there. */
int tonewire_live_is_alive(tonewire_live *live);

/*
 * The raw input channel, mono, for whoever wants to look at it (a tuner). Copies up to
 * `capacity` samples into `dst` and returns how many. Samples the reader was too slow
 * to take are dropped, never blocking the audio thread.
 */
int tonewire_live_read_tap(tonewire_live *live, float *dst, int capacity);

/* ---- The effect chain ------------------------------------------------------------ */

/*
 * Two slots, run in order on the guitar after the input gain: an amp (a Neural Amp
 * Modeler .nam capture) and a cabinet (a .wav impulse response, or a .nam capture of
 * one). Each is mono in, mono out.
 */
enum {
    TONEWIRE_LIVE_SLOT_AMP = 0,
    TONEWIRE_LIVE_SLOT_CAB = 1,
    TONEWIRE_LIVE_SLOTS = 2
};

/*
 * Loads `path` into `slot`, replacing what was there; NULL or "" empties it. Loading is
 * slow (parse, allocate, prewarm) and happens here, on the calling thread, while the old
 * model keeps playing; the swap is then instant. Returns 0, or -1 with a message in `error`.
 * Call from one control thread at a time.
 */
int tonewire_live_set_slot(tonewire_live *live, int slot, const char *path, char *error, int error_capacity);

void tonewire_live_set_slot_bypass(tonewire_live *live, int slot, int bypass);

/* 1 if the slot holds a model, filling what is known about it. */
int tonewire_live_slot_info(tonewire_live *live, int slot, double *expected_rate, int *rate_ok,
                          int *impulse_response);

/* ---- Pedals ------------------------------------------------------------------------ */

/*
 * Effects around the amp: up to eight pedals, each before the amp (PRE: mono, on the
 * guitar, where a gate or a drive goes) or after the cabinet (POST: stereo, where delay
 * and reverb go). Within a position they run in index order. A pedal is a
 * `tonewire_effect`, so it is either built-in DSP (TONEWIRE_EFFECT_GATE, _OVERDRIVE,
 * _DELAY, _REVERB) or a hosted CLAP plugin - including one you wrote.
 *
 * With a stereo input and nothing before the amp, POST pedals get the pair as it came in.
 */
enum {
    TONEWIRE_LIVE_PRE = 0,
    TONEWIRE_LIVE_POST = 1,
    TONEWIRE_LIVE_PEDALS = 8
};

/*
 * Puts a built-in effect of `type` in `pedal` at `position`, replacing what was there;
 * type 0 empties it. `params` (may be NULL) holds `param_count` values by parameter
 * index, applied before the pedal is heard, so it never plays a block at its defaults.
 * Returns 0, or -1 for an unknown type or index. Call from one control thread at a time.
 */
int tonewire_live_set_pedal(tonewire_live *live, int pedal, int type, int position,
                          const float *params, int param_count);

/*
 * Puts the CLAP plugin `plugin_id` in `pedal` (see tonewire_clap.h for where plugins are
 * looked for). The plugin runs in this process: one that crashes takes the app with it.
 * Returns 0, or -1 with a message in `error`.
 */
int tonewire_live_set_pedal_plugin(tonewire_live *live, int pedal, const char *plugin_id, int position,
                                 char *error, int error_capacity);

/*
 * Sets a parameter of the pedal's effect: an index for built-in effects, the plugin's own
 * parameter id for a CLAP plugin. Delivered to the audio thread through a queue, applied
 * at the start of the next block. Dropped if the pedal has been replaced meanwhile.
 */
void tonewire_live_set_pedal_param(tonewire_live *live, int pedal, int param, float value);

void tonewire_live_set_pedal_bypass(tonewire_live *live, int pedal, int bypass);

/* The effect type in `pedal` (TONEWIRE_EFFECT_*), or 0 when it is empty. */
int tonewire_live_pedal_type(tonewire_live *live, int pedal);

/*
 * A CLAP pedal's parameters: how many, and each one's id (what set_pedal_param takes),
 * name (`name` holds at least 64 bytes) and range. 0 parameters for a built-in pedal,
 * whose parameters are the TONEWIRE_*_ indices. Info returns 0 on success.
 */
int tonewire_live_pedal_param_count(tonewire_live *live, int pedal);
int tonewire_live_pedal_param_info(tonewire_live *live, int pedal, int index, uint32_t *id, char *name,
                                 double *min, double *max, double *default_value);

/*
 * Peak share of the block time the chain (pedals and models) used since the last read
 * (0.5 = half the budget). Near 1 means dropouts: a bigger buffer or a lighter model.
 */
float tonewire_live_dsp_load(tonewire_live *live);

#ifdef __cplusplus
}
#endif

#endif
