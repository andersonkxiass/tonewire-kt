// SPDX-License-Identifier: MIT
/*
 * tonewire_live — see tonewire_live.h for what this is and why it looks the way it does.
 *
 * Threads: open/close/set/read run on whatever JVM thread calls them. The callbacks run
 * on CoreAudio's real-time threads (one, or two when input and output are different
 * devices). Everything the two sides share is a C11 atomic or a single-producer /
 * single-consumer ring; nothing in a callback allocates, locks or logs.
 */

#include "tonewire_live.h"
#include "tonewire_nam.h"
#include "tonewire_limiter.h"
#include "tonewire_effects.h"
#include "tonewire_clap.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <xmmintrin.h>
#endif

/* The largest block CoreAudio will hand a callback. Asked of each unit, and what the
 * scratch buffers are sized for. */
#define LIVE_MAX_FRAMES 4096
#define LIVE_MAX_INPUT_CHANNELS 64

/* Power of two, so indices mask rather than divide. */
#define TAP_CAPACITY (1 << 15)
#define RING_CAPACITY (1 << 14)
#define PARAM_QUEUE (1 << 8)

/* ---- Small helpers ------------------------------------------------------------- */

static uint32_t float_bits(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static float bits_float(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

/* For non-negative floats the bit patterns order the same way as the values, so an
 * atomic max over the bits is an atomic max over the peaks. */
static void atomic_peak(_Atomic uint32_t *slot, float value) {
    uint32_t next = float_bits(value);
    uint32_t seen = atomic_load_explicit(slot, memory_order_relaxed);
    while (next > seen &&
           !atomic_compare_exchange_weak_explicit(slot, &seen, next, memory_order_relaxed,
                                                  memory_order_relaxed)) {
    }
}

static AudioObjectPropertyAddress address(AudioObjectPropertySelector selector,
                                          AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = {selector, scope, kAudioObjectPropertyElementMain};
    return a;
}

static uint32_t get_u32(AudioObjectID object, AudioObjectPropertySelector selector,
                        AudioObjectPropertyScope scope, uint32_t fallback) {
    AudioObjectPropertyAddress a = address(selector, scope);
    UInt32 value = 0, size = sizeof value;
    if (AudioObjectGetPropertyData(object, &a, 0, NULL, &size, &value) != noErr) return fallback;
    return value;
}

static double get_rate(AudioObjectID device) {
    AudioObjectPropertyAddress a = address(kAudioDevicePropertyNominalSampleRate,
                                           kAudioObjectPropertyScopeGlobal);
    Float64 rate = 0;
    UInt32 size = sizeof rate;
    if (AudioObjectGetPropertyData(device, &a, 0, NULL, &size, &rate) != noErr) return 0;
    return rate;
}

static int channel_count(AudioObjectID device, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = address(kAudioDevicePropertyStreamConfiguration, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &a, 0, NULL, &size) != noErr || size == 0) return 0;
    AudioBufferList *list = malloc(size);
    if (!list) return 0;
    int channels = 0;
    if (AudioObjectGetPropertyData(device, &a, 0, NULL, &size, list) == noErr) {
        for (UInt32 i = 0; i < list->mNumberBuffers; i++) channels += (int)list->mBuffers[i].mNumberChannels;
    }
    free(list);
    return channels;
}

static AudioObjectID default_device(AudioObjectPropertySelector selector) {
    return get_u32(kAudioObjectSystemObject, selector, kAudioObjectPropertyScopeGlobal,
                   kAudioObjectUnknown);
}

static int device_alive(AudioObjectID device) {
    return get_u32(device, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, 0) != 0;
}

/*
 * What a device adds between the converter and the client, in frames, on one side:
 * the hardware's latency, the safety offset CoreAudio keeps, the first stream's own
 * latency, and one buffer.
 */
/* The latency of the device's first stream on that side: its own processing, such as
 * the MacBook speakers' protection DSP (~420 frames). */
static uint32_t stream_latency(AudioObjectID device, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress a = address(kAudioDevicePropertyStreams, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &a, 0, NULL, &size) == noErr && size >= sizeof(AudioStreamID)) {
        AudioStreamID streams[16];
        if (size > sizeof streams) size = sizeof streams;
        if (AudioObjectGetPropertyData(device, &a, 0, NULL, &size, streams) == noErr) {
            return get_u32(streams[0], kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, 0);
        }
    }
    return 0;
}

/* Device latency + safety offset + buffer, without the stream's. */
static uint32_t device_side_latency(AudioObjectID device, AudioObjectPropertyScope scope) {
    return get_u32(device, kAudioDevicePropertyLatency, scope, 0) +
           get_u32(device, kAudioDevicePropertySafetyOffset, scope, 0) +
           get_u32(device, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, 0);
}

static uint32_t side_latency(AudioObjectID device, AudioObjectPropertyScope scope) {
    return device_side_latency(device, scope) + stream_latency(device, scope);
}

/* ---- Device list and change notifications ------------------------------------ */

static _Atomic int devices_generation = 0;
static pthread_once_t listeners_once = PTHREAD_ONCE_INIT;

static OSStatus on_devices_changed(AudioObjectID object, UInt32 count,
                                   const AudioObjectPropertyAddress *addresses, void *context) {
    (void)object; (void)count; (void)addresses; (void)context;
    atomic_fetch_add(&devices_generation, 1);
    return noErr;
}

static void install_listeners(void) {
    const AudioObjectPropertySelector watched[] = {
        kAudioHardwarePropertyDevices,
        kAudioHardwarePropertyDefaultInputDevice,
        kAudioHardwarePropertyDefaultOutputDevice,
    };
    for (size_t i = 0; i < sizeof watched / sizeof watched[0]; i++) {
        AudioObjectPropertyAddress a = address(watched[i], kAudioObjectPropertyScopeGlobal);
        AudioObjectAddPropertyListener(kAudioObjectSystemObject, &a, on_devices_changed, NULL);
    }
}

int tonewire_live_devices_generation(void) {
    pthread_once(&listeners_once, install_listeners);
    return atomic_load(&devices_generation);
}

int tonewire_live_list_devices(uint32_t *ids, int capacity) {
    pthread_once(&listeners_once, install_listeners);
    AudioObjectPropertyAddress a = address(kAudioHardwarePropertyDevices,
                                           kAudioObjectPropertyScopeGlobal);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, NULL, &size) != noErr) return 0;
    int count = (int)(size / sizeof(AudioObjectID));
    if (count == 0 || ids == NULL || capacity <= 0) return count;

    AudioObjectID *all = malloc(size);
    if (!all) return 0;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &size, all) != noErr) {
        free(all);
        return 0;
    }
    count = (int)(size / sizeof(AudioObjectID));
    for (int i = 0; i < count && i < capacity; i++) ids[i] = all[i];
    free(all);
    return count;
}

int tonewire_live_device_info(uint32_t id, char *name, int name_capacity,
                            int *input_channels, int *output_channels,
                            double *sample_rate, uint32_t *transport, int *flags) {
    if (!device_alive(id)) return -1;

    if (name && name_capacity > 0) {
        name[0] = '\0';
        AudioObjectPropertyAddress a = address(kAudioObjectPropertyName,
                                               kAudioObjectPropertyScopeGlobal);
        CFStringRef cf = NULL;
        UInt32 size = sizeof cf;
        if (AudioObjectGetPropertyData(id, &a, 0, NULL, &size, &cf) == noErr && cf) {
            CFStringGetCString(cf, name, name_capacity, kCFStringEncodingUTF8);
            CFRelease(cf);
        }
    }
    if (input_channels) *input_channels = channel_count(id, kAudioObjectPropertyScopeInput);
    if (output_channels) *output_channels = channel_count(id, kAudioObjectPropertyScopeOutput);
    if (sample_rate) *sample_rate = get_rate(id);
    if (transport) *transport = get_u32(id, kAudioDevicePropertyTransportType,
                                        kAudioObjectPropertyScopeGlobal, 0);
    if (flags) {
        int f = TONEWIRE_LIVE_ALIVE;
        if (id == default_device(kAudioHardwarePropertyDefaultInputDevice)) f |= TONEWIRE_LIVE_DEFAULT_INPUT;
        if (id == default_device(kAudioHardwarePropertyDefaultOutputDevice)) f |= TONEWIRE_LIVE_DEFAULT_OUTPUT;
        *flags = f;
    }
    return 0;
}

/* ---- The stream ---------------------------------------------------------------- */

/* A loaded model in a slot, with the gain that brings it to a standard level. */
typedef struct {
    tonewire_nam *model;
    float normalize;
} live_model;

/* A pedal: an effect and where it sits. Immutable once published; replaced whole. */
typedef struct {
    tonewire_effect *effect;
    int position;
    /* Unique per pedal ever made on this stream, so a parameter queued for a pedal that
     * has since been replaced is recognised and dropped rather than sent to its successor. */
    uint32_t generation;
} live_pedal;

/* A parameter change on its way from the control thread to the audio thread. */
typedef struct {
    int pedal;
    uint32_t generation;
    int param;
    float value;
} live_param;

struct tonewire_live {
    AudioUnit in_unit;   /* Input side; also the output when both are one device. */
    AudioUnit out_unit;  /* Output side, only in the ring path (two devices, no aggregate). */
    /* Two devices joined into one private aggregate device: one clock, one callback, no
     * ring. 0 when the devices are one, or the aggregate could not be made. */
    AudioObjectID aggregate;
    /* The aggregate's output channel where the output device's first channel lands. */
    int out_offset;
    AudioObjectID in_device;
    AudioObjectID out_device;
    int same_device;
    int in_channels;
    int out_channels;
    double sample_rate;
    int buffer_frames;
    /* Each device's rate before open() changed it, or 0 if it was left alone. The rate is
     * a system-wide setting; close() puts back what it found. */
    double in_rate_before;
    double out_rate_before;

    _Atomic int channel;
    /* 1: read `channel` and the one after it as left and right (a modeler's stereo
     * output, often USB 1/2 on a modeler), and play them as a pair. */
    _Atomic int stereo;
    _Atomic uint32_t in_gain;
    _Atomic uint32_t out_gain;
    _Atomic int monitor;

    /* After the output gain: holds the peaks under -1 dBFS, so the volume can go up to
     * where other apps play without clipping. Touched only by the thread that writes the
     * output; `limit_db` is the deepest reduction since the last read, as float bits. */
    tonewire_limiter limiter;
    _Atomic uint32_t limit_db;
    /* Scratch for the output stage, here rather than on the audio thread's stack. */
    float out_l[LIVE_MAX_FRAMES];
    float out_r[LIVE_MAX_FRAMES];

    _Atomic uint32_t in_peak;
    _Atomic uint32_t out_peak;
    _Atomic int clips;
    _Atomic int xruns;

    /* The chain: amp then cabinet. Swapped whole by the control thread; see retire(). */
    _Atomic(live_model *) slot[TONEWIRE_LIVE_SLOTS];
    _Atomic int slot_bypass[TONEWIRE_LIVE_SLOTS];
    /* Pedals before the amp and after the cabinet; see tonewire_live.h. */
    _Atomic(live_pedal *) pedal[TONEWIRE_LIVE_PEDALS];
    _Atomic int pedal_bypass[TONEWIRE_LIVE_PEDALS];
    uint32_t pedal_generation; /* control thread only */
    /* Parameter changes: control thread writes, audio thread applies. */
    live_param params[PARAM_QUEUE];
    _Atomic uint32_t params_write;
    _Atomic uint32_t params_read;
    /* The right channel a mono pedal is handed and whose output is thrown away. */
    float pedal_scratch[LIVE_MAX_FRAMES];

    /* 1 while pull_input runs, and a count of the times it has finished: what tells the
     * control thread that a model it swapped out is no longer being read. */
    _Atomic int in_callback;
    _Atomic uint32_t epoch;
    /* Peak share of a block's time the chain took, as float bits. */
    _Atomic uint32_t dsp_load;
    double seconds_per_tick;

    /* AudioUnitRender writes the input here: one buffer per device input channel. */
    AudioBufferList *in_list;
    float *in_storage;
    /* The chosen channel after gain, ready for the output: left in `mono`, right in
     * `right` (a copy of the left when the input is mono, or after the mono chain). */
    float mono[LIVE_MAX_FRAMES];
    float right[LIVE_MAX_FRAMES];

    /* Tap for the tuner: audio thread writes, JVM thread reads. */
    float tap[TAP_CAPACITY];
    _Atomic uint32_t tap_write;
    _Atomic uint32_t tap_read;

    /* Two-device path: input callback writes, output callback reads. */
    float ring[RING_CAPACITY];
    float ring_right[RING_CAPACITY];
    _Atomic uint32_t ring_write;
    _Atomic uint32_t ring_read;
    uint32_t ring_target;  /* Fill the output aims to keep, in frames. */
    int primed;
};

/*
 * Pulls the input block and does everything that happens to it before the output:
 * meter, clip check, tap, gain. Leaves the result in live->mono. Returns 0 on failure,
 * in which case mono is silence.
 */
/*
 * Tiny values left in a model's state after the input goes quiet are denormals, and on
 * x86 each one costs a hundred times a normal multiply - enough to turn a quiet moment
 * into a dropout. Flush them to zero on this thread.
 */
static void flush_denormals(void) {
#if defined(__x86_64__)
    _mm_setcsr(_mm_getcsr() | 0x8040); /* FTZ | DAZ */
#elif defined(__aarch64__)
    uint64_t fpcr;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    __asm__ volatile("msr fpcr, %0" : : "r"(fpcr | (1ULL << 24))); /* FZ */
#endif
}

/* The pedal at `i` if it is in `position` and not bypassed, else NULL. */
static live_pedal *active_pedal(tonewire_live *live, int i, int position) {
    live_pedal *p = atomic_load(&live->pedal[i]);
    if (!p || p->position != position) return NULL;
    if (atomic_load_explicit(&live->pedal_bypass[i], memory_order_relaxed)) return NULL;
    return p;
}

/* True if anything runs on the mono signal: a model that is not bypassed, or a PRE pedal. */
static int mono_chain_active(tonewire_live *live) {
    for (int i = 0; i < TONEWIRE_LIVE_SLOTS; i++) {
        if (atomic_load(&live->slot[i]) && !atomic_load_explicit(&live->slot_bypass[i], memory_order_relaxed)) return 1;
    }
    for (int i = 0; i < TONEWIRE_LIVE_PEDALS; i++) {
        if (active_pedal(live, i, TONEWIRE_LIVE_PRE)) return 1;
    }
    return 0;
}

/* Applies the parameter changes queued since the last block, to pedals that still exist. */
static void apply_params(tonewire_live *live) {
    uint32_t r = atomic_load_explicit(&live->params_read, memory_order_relaxed);
    const uint32_t w = atomic_load_explicit(&live->params_write, memory_order_acquire);
    for (; r != w; r++) {
        const live_param *cmd = &live->params[r & (PARAM_QUEUE - 1)];
        live_pedal *p = atomic_load(&live->pedal[cmd->pedal]);
        if (p && p->generation == cmd->generation) tonewire_effect_set_param(p->effect, cmd->param, cmd->value);
    }
    atomic_store_explicit(&live->params_read, r, memory_order_release);
}

/* Runs the pedals at PRE over live->mono. Returns 1 if any ran. */
static int run_pre_pedals(tonewire_live *live, UInt32 frames) {
    int ran = 0;
    for (int i = 0; i < TONEWIRE_LIVE_PEDALS; i++) {
        live_pedal *p = active_pedal(live, i, TONEWIRE_LIVE_PRE);
        if (!p) continue;
        /* Effects are stereo; a mono one is handed a copy as its right side. */
        memcpy(live->pedal_scratch, live->mono, frames * sizeof(float));
        tonewire_effect_process(p->effect, live->mono, live->pedal_scratch, (int)frames);
        ran = 1;
    }
    return ran;
}

/* Runs the amp and cabinet models over live->mono. Returns 1 if any ran. */
static int run_models(tonewire_live *live, UInt32 frames) {
    int ran = 0;
    for (int i = 0; i < TONEWIRE_LIVE_SLOTS; i++) {
        live_model *m = atomic_load(&live->slot[i]);
        if (!m || atomic_load_explicit(&live->slot_bypass[i], memory_order_relaxed)) continue;
        tonewire_nam_process(m->model, live->mono, (int)frames);
        if (m->normalize != 1.f) {
            for (UInt32 f = 0; f < frames; f++) live->mono[f] *= m->normalize;
        }
        ran = 1;
    }
    return ran;
}

/* Runs the pedals at POST over live->mono (left) and live->right. Returns 1 if any ran. */
static int run_post_pedals(tonewire_live *live, UInt32 frames) {
    int ran = 0;
    for (int i = 0; i < TONEWIRE_LIVE_PEDALS; i++) {
        live_pedal *p = active_pedal(live, i, TONEWIRE_LIVE_POST);
        if (!p) continue;
        tonewire_effect_process(p->effect, live->mono, live->right, (int)frames);
        ran = 1;
    }
    return ran;
}

/*
 * Everything between the input gain and the output: PRE pedals and the models on the
 * mono guitar, then POST pedals in stereo. Records what share of the block it cost.
 */
static void run_chain(tonewire_live *live, UInt32 frames, int stereo) {
    apply_params(live);
    const uint64_t start = mach_absolute_time();
    int ran = 0;
    if (mono_chain_active(live)) {
        /* The models are mono: a stereo input is summed into them, and the result
         * played on both sides. */
        if (stereo) {
            for (UInt32 i = 0; i < frames; i++) live->mono[i] = 0.5f * (live->mono[i] + live->right[i]);
        }
        ran |= run_pre_pedals(live, frames);
        ran |= run_models(live, frames);
        memcpy(live->right, live->mono, frames * sizeof(float));
    }
    ran |= run_post_pedals(live, frames);
    if (!ran || live->sample_rate <= 0) return;
    const double spent = (double)(mach_absolute_time() - start) * live->seconds_per_tick;
    const double budget = frames / live->sample_rate;
    atomic_peak(&live->dsp_load, (float)(spent / budget));
}

static int pull_input(tonewire_live *live, AudioUnitRenderActionFlags *flags,
                      const AudioTimeStamp *time, UInt32 frames) {
    if (frames > LIVE_MAX_FRAMES) frames = LIVE_MAX_FRAMES;
    /* Sequentially consistent on purpose: retire() relies on this store being ordered
     * before the slot and pedal loads in run_chain. */
    atomic_store(&live->in_callback, 1);
    flush_denormals();
    for (UInt32 i = 0; i < live->in_list->mNumberBuffers; i++) {
        live->in_list->mBuffers[i].mDataByteSize = frames * sizeof(float);
    }
    OSStatus err = AudioUnitRender(live->in_unit, flags, time, 1, frames, live->in_list);
    if (err != noErr) {
        memset(live->mono, 0, frames * sizeof(float));
        memset(live->right, 0, frames * sizeof(float));
        atomic_fetch_add_explicit(&live->xruns, 1, memory_order_relaxed);
        atomic_fetch_add(&live->epoch, 1);
        atomic_store(&live->in_callback, 0);
        return 0;
    }

    int channel = atomic_load_explicit(&live->channel, memory_order_relaxed);
    const int stereo = atomic_load_explicit(&live->stereo, memory_order_relaxed) &&
                       channel + 1 < (int)live->in_list->mNumberBuffers;
    const float *in = (const float *)live->in_list->mBuffers[channel].mData;
    const float *in_r = stereo ? (const float *)live->in_list->mBuffers[channel + 1].mData : in;
    const float gain = bits_float(atomic_load_explicit(&live->in_gain, memory_order_relaxed));

    float peak = 0.f;
    uint32_t w = atomic_load_explicit(&live->tap_write, memory_order_relaxed);
    for (UInt32 i = 0; i < frames; i++) {
        const float l = in[i], rr = in_r[i];
        const float a = fmaxf(fabsf(l), fabsf(rr));
        if (a > peak) peak = a;
        live->tap[w & (TAP_CAPACITY - 1)] = stereo ? 0.5f * (l + rr) : l;
        w++;
        live->mono[i] = l * gain;
        live->right[i] = rr * gain;
    }
    atomic_store_explicit(&live->tap_write, w, memory_order_release);
    atomic_peak(&live->in_peak, peak);
    if (peak >= 0.999f) atomic_fetch_add_explicit(&live->clips, 1, memory_order_relaxed);

    run_chain(live, frames, stereo);

    atomic_fetch_add(&live->epoch, 1);
    atomic_store(&live->in_callback, 0);
    return 1;
}

/* Writes `left`/`right` to the output, applying the output gain: left to the first
 * channel, right to the second, and the pair repeated on any further channels. NULL
 * plays silence. */
static void write_output(tonewire_live *live, const float *left, const float *right,
                         AudioBufferList *out, UInt32 frames) {
    const int monitor = atomic_load_explicit(&live->monitor, memory_order_relaxed);
    const float gain = monitor ? bits_float(atomic_load_explicit(&live->out_gain, memory_order_relaxed)) : 0.f;
    float *l = live->out_l, *r = live->out_r;
    for (UInt32 i = 0; i < frames; i++) {
        l[i] = left ? left[i] * gain : 0.f;
        r[i] = right ? right[i] * gain : 0.f;
    }
    tonewire_limiter_process(&live->limiter, l, r, (int)frames);
    const float reduction = tonewire_limiter_take_reduction_db(&live->limiter);
    if (reduction > 0.f) atomic_peak(&live->limit_db, reduction);

    float peak = 0.f;
    for (UInt32 b = 0; b < out->mNumberBuffers; b++) {
        float *dst = (float *)out->mBuffers[b].mData;
        if (!dst) continue;
        const float *src = (b & 1) ? r : l;
        for (UInt32 i = 0; i < frames; i++) {
            dst[i] = src[i];
            const float a = fabsf(src[i]);
            if (a > peak) peak = a;
        }
    }
    atomic_peak(&live->out_peak, peak);
}

/* One device: the output asks for a block, and the input is pulled to fill it. */
static OSStatus render_same_device(void *ref, AudioUnitRenderActionFlags *flags,
                                   const AudioTimeStamp *time, UInt32 bus, UInt32 frames,
                                   AudioBufferList *out) {
    (void)bus;
    tonewire_live *live = ref;
    if (frames > LIVE_MAX_FRAMES) frames = LIVE_MAX_FRAMES;
    pull_input(live, flags, time, frames);
    write_output(live, live->mono, live->right, out, frames);
    return noErr;
}

/* Two devices, input side: CoreAudio says input is ready; take it and queue it. */
static OSStatus input_ready(void *ref, AudioUnitRenderActionFlags *flags,
                            const AudioTimeStamp *time, UInt32 bus, UInt32 frames,
                            AudioBufferList *unused) {
    (void)bus; (void)unused;
    tonewire_live *live = ref;
    if (frames > LIVE_MAX_FRAMES) frames = LIVE_MAX_FRAMES;
    pull_input(live, flags, time, frames);

    uint32_t w = atomic_load_explicit(&live->ring_write, memory_order_relaxed);
    const uint32_t r = atomic_load_explicit(&live->ring_read, memory_order_acquire);
    if ((w - r) + frames > RING_CAPACITY) {
        /* The output has stopped taking; drop rather than overwrite what it may read. */
        atomic_fetch_add_explicit(&live->xruns, 1, memory_order_relaxed);
        return noErr;
    }
    for (UInt32 i = 0; i < frames; i++) {
        live->ring[(w + i) & (RING_CAPACITY - 1)] = live->mono[i];
        live->ring_right[(w + i) & (RING_CAPACITY - 1)] = live->right[i];
    }
    atomic_store_explicit(&live->ring_write, w + frames, memory_order_release);
    return noErr;
}

/* Two devices, output side. Keeps the ring near its target fill: the two clocks are
 * never exactly the same, so it drifts, and is nudged back by skipping or waiting. */
static OSStatus render_from_ring(void *ref, AudioUnitRenderActionFlags *flags,
                                 const AudioTimeStamp *time, UInt32 bus, UInt32 frames,
                                 AudioBufferList *out) {
    (void)flags; (void)time; (void)bus;
    tonewire_live *live = ref;
    if (frames > LIVE_MAX_FRAMES) frames = LIVE_MAX_FRAMES;

    const uint32_t w = atomic_load_explicit(&live->ring_write, memory_order_acquire);
    uint32_t r = atomic_load_explicit(&live->ring_read, memory_order_relaxed);
    uint32_t available = w - r;

    if (!live->primed) {
        if (available < live->ring_target + frames) {
            write_output(live, NULL, NULL, out, frames);
            return noErr;
        }
        live->primed = 1;
    }
    if (available < frames) {
        /* Ran dry: play silence and build the cushion back up before resuming. */
        live->primed = 0;
        atomic_fetch_add_explicit(&live->xruns, 1, memory_order_relaxed);
        write_output(live, NULL, NULL, out, frames);
        return noErr;
    }
    if (available > live->ring_target * 3 + frames) {
        /* Input clock running fast: skip ahead rather than let latency grow. */
        r = w - (live->ring_target + frames);
        available = w - r;
    }

    float block[LIVE_MAX_FRAMES], block_right[LIVE_MAX_FRAMES];
    for (UInt32 i = 0; i < frames; i++) {
        block[i] = live->ring[(r + i) & (RING_CAPACITY - 1)];
        block_right[i] = live->ring_right[(r + i) & (RING_CAPACITY - 1)];
    }
    atomic_store_explicit(&live->ring_read, r + frames, memory_order_release);
    write_output(live, block, block_right, out, frames);
    return noErr;
}

/* ---- Opening --------------------------------------------------------------------- */

static AudioUnit new_hal_unit(void) {
    AudioComponentDescription desc = {0};
    desc.componentType = kAudioUnitType_Output;
    desc.componentSubType = kAudioUnitSubType_HALOutput;
    desc.componentManufacturer = kAudioUnitManufacturer_Apple;
    AudioComponent comp = AudioComponentFindNext(NULL, &desc);
    if (!comp) return NULL;
    AudioUnit unit = NULL;
    if (AudioComponentInstanceNew(comp, &unit) != noErr) return NULL;
    return unit;
}

static AudioStreamBasicDescription float_format(double rate, int channels) {
    AudioStreamBasicDescription f = {0};
    f.mSampleRate = rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagIsNonInterleaved;
    f.mBytesPerPacket = sizeof(float);
    f.mFramesPerPacket = 1;
    f.mBytesPerFrame = sizeof(float);
    f.mChannelsPerFrame = (UInt32)channels;
    f.mBitsPerChannel = 32;
    return f;
}

static void set_buffer_frames(AudioObjectID device, int frames) {
    if (frames <= 0) return;
    AudioObjectPropertyAddress a = address(kAudioDevicePropertyBufferFrameSize,
                                           kAudioObjectPropertyScopeGlobal);
    UInt32 value = (UInt32)frames;
    AudioObjectSetPropertyData(device, &a, 0, NULL, sizeof value, &value);
}

/* A rate change is asynchronous; wait (briefly) until the device reports it. */
static void set_rate(AudioObjectID device, double rate) {
    if (rate <= 0 || get_rate(device) == rate) return;
    AudioObjectPropertyAddress a = address(kAudioDevicePropertyNominalSampleRate,
                                           kAudioObjectPropertyScopeGlobal);
    Float64 value = rate;
    if (AudioObjectSetPropertyData(device, &a, 0, NULL, sizeof value, &value) != noErr) return;
    for (int i = 0; i < 50 && get_rate(device) != rate; i++) usleep(10 * 1000);
}

static CFStringRef device_uid(AudioObjectID device) {
    AudioObjectPropertyAddress a = address(kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal);
    CFStringRef uid = NULL;
    UInt32 size = sizeof uid;
    if (AudioObjectGetPropertyData(device, &a, 0, NULL, &size, &uid) != noErr) return NULL;
    return uid;
}

/*
 * Joins `input` and `output` into a private aggregate device (visible to this process
 * only, gone when it exits): the output's clock drives both, and the HAL resamples the
 * input to follow it. One callback then reads and writes, as with a single interface,
 * and the ring the two-device path needs - two buffers of latency - goes away. This is
 * the usual way CoreAudio hosts run duplex across two devices. Returns 0 on failure.
 */
static AudioObjectID create_aggregate(AudioObjectID input, AudioObjectID output) {
    CFStringRef in_uid = device_uid(input), out_uid = device_uid(output);
    AudioObjectID aggregate = 0;
    if (in_uid && out_uid) {
        const int one = 1;
        CFNumberRef yes = CFNumberCreate(NULL, kCFNumberIntType, &one);
        CFMutableDictionaryRef in_sub = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFMutableDictionaryRef out_sub = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDictionarySetValue(in_sub, CFSTR(kAudioSubDeviceUIDKey), in_uid);
        CFDictionarySetValue(in_sub, CFSTR(kAudioSubDeviceDriftCompensationKey), yes);
        CFDictionarySetValue(out_sub, CFSTR(kAudioSubDeviceUIDKey), out_uid);
        /* Input first, so its channels keep their numbers in the aggregate. */
        const void *subs[] = {in_sub, out_sub};
        CFArrayRef list = CFArrayCreate(NULL, subs, 2, &kCFTypeArrayCallBacks);
        /* Unique per open: a second app on the engine, or a stale one, must not collide. */
        CFStringRef uid = CFStringCreateWithFormat(NULL, NULL, CFSTR("io.github.andersonkxiass.tonewire.live.%d.%llu"),
                                                   getpid(), (unsigned long long)mach_absolute_time());
        CFMutableDictionaryRef desc = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDictionarySetValue(desc, CFSTR(kAudioAggregateDeviceNameKey), CFSTR("Tonewire"));
        CFDictionarySetValue(desc, CFSTR(kAudioAggregateDeviceUIDKey), uid);
        CFDictionarySetValue(desc, CFSTR(kAudioAggregateDeviceIsPrivateKey), yes);
        CFDictionarySetValue(desc, CFSTR(kAudioAggregateDeviceSubDeviceListKey), list);
        CFDictionarySetValue(desc, CFSTR(kAudioAggregateDeviceMainSubDeviceKey), out_uid);
        if (AudioHardwareCreateAggregateDevice(desc, &aggregate) != noErr) aggregate = 0;
        CFRelease(desc); CFRelease(uid); CFRelease(list); CFRelease(in_sub); CFRelease(out_sub); CFRelease(yes);
    }
    if (in_uid) CFRelease(in_uid);
    if (out_uid) CFRelease(out_uid);
    if (!aggregate) return 0;
    /* The HAL builds it asynchronously: wait until both sides show up. */
    for (int i = 0; i < 100; i++) {
        if (channel_count(aggregate, kAudioObjectPropertyScopeInput) >= channel_count(input, kAudioObjectPropertyScopeInput) &&
            channel_count(aggregate, kAudioObjectPropertyScopeOutput) >= channel_count(output, kAudioObjectPropertyScopeOutput)) {
            return aggregate;
        }
        usleep(10 * 1000);
    }
    AudioHardwareDestroyAggregateDevice(aggregate);
    return 0;
}

static void dispose_unit(AudioUnit unit) {
    if (!unit) return;
    AudioOutputUnitStop(unit);
    AudioUnitUninitialize(unit);
    AudioComponentInstanceDispose(unit);
}

void tonewire_live_close(tonewire_live *live) {
    if (!live) return;
    /* Output first: in the two-device path it is the reader of what input writes. */
    dispose_unit(live->out_unit);
    dispose_unit(live->in_unit);
    if (live->aggregate) AudioHardwareDestroyAggregateDevice(live->aggregate);
    if (live->in_rate_before > 0) set_rate(live->in_device, live->in_rate_before);
    if (!live->same_device && live->out_rate_before > 0) set_rate(live->out_device, live->out_rate_before);
    /* Both units are stopped: nothing reads the slots any more. */
    for (int i = 0; i < TONEWIRE_LIVE_SLOTS; i++) {
        live_model *m = atomic_exchange(&live->slot[i], NULL);
        if (m) {
            tonewire_nam_free(m->model);
            free(m);
        }
    }
    for (int i = 0; i < TONEWIRE_LIVE_PEDALS; i++) {
        live_pedal *p = atomic_exchange(&live->pedal[i], NULL);
        if (p) {
            tonewire_effect_destroy(p->effect);
            free(p);
        }
    }
    free(live->in_list);
    free(live->in_storage);
    free(live);
}

#define FAIL(code, err) do { *stage = (code); *status = (int)(err); tonewire_live_close(live); return NULL; } while (0)

static tonewire_live *open_route(uint32_t input_device, int input_channel,
                               uint32_t output_device, int buffer_frames,
                               double sample_rate, int use_aggregate, int *stage, int *status) {
    *stage = TONEWIRE_LIVE_OK;
    *status = 0;

    tonewire_live *live = calloc(1, sizeof *live);
    if (!live) { *stage = TONEWIRE_LIVE_ERR_ALLOC; return NULL; }

    live->in_device = input_device;
    live->out_device = output_device;
    live->same_device = input_device == output_device;
    live->in_channels = channel_count(input_device, kAudioObjectPropertyScopeInput);
    live->out_channels = channel_count(output_device, kAudioObjectPropertyScopeOutput);
    if (live->in_channels <= 0 || live->out_channels <= 0) FAIL(TONEWIRE_LIVE_ERR_DEVICE, 0);
    if (live->in_channels > LIVE_MAX_INPUT_CHANNELS) live->in_channels = LIVE_MAX_INPUT_CHANNELS;
    if (input_channel < 0 || input_channel >= live->in_channels) FAIL(TONEWIRE_LIVE_ERR_CHANNEL, 0);

    atomic_store(&live->channel, input_channel);
    atomic_store(&live->in_gain, float_bits(1.f));
    atomic_store(&live->out_gain, float_bits(1.f));
    atomic_store(&live->monitor, 0);
    mach_timebase_info_data_t timebase;
    mach_timebase_info(&timebase);
    live->seconds_per_tick = (double)timebase.numer / (double)timebase.denom / 1e9;

    const double in_before = get_rate(input_device);
    const double out_before = get_rate(output_device);
    set_rate(input_device, sample_rate);
    if (!live->same_device) set_rate(output_device, sample_rate > 0 ? sample_rate : get_rate(input_device));
    if (get_rate(input_device) != in_before) live->in_rate_before = in_before;
    if (!live->same_device && get_rate(output_device) != out_before) live->out_rate_before = out_before;
    set_buffer_frames(input_device, buffer_frames);
    if (!live->same_device) set_buffer_frames(output_device, buffer_frames);

    /* The device the units run on: the input's, or the aggregate of both. */
    AudioObjectID io_device = input_device;
    if (!live->same_device && use_aggregate) {
        live->aggregate = create_aggregate(input_device, output_device);
        if (!live->aggregate) FAIL(TONEWIRE_LIVE_ERR_DEVICE, 0);
        live->out_offset = channel_count(input_device, kAudioObjectPropertyScopeOutput);
        set_rate(live->aggregate, get_rate(output_device));
        set_buffer_frames(live->aggregate, buffer_frames);
        io_device = live->aggregate;
    }
    /* One unit reads and writes: a single device, or the aggregate. */
    const int duplex = live->same_device || live->aggregate;

    live->sample_rate = get_rate(io_device);
    live->buffer_frames = (int)get_u32(io_device, kAudioDevicePropertyBufferFrameSize,
                                       kAudioObjectPropertyScopeGlobal, 0);
    if (live->sample_rate <= 0) FAIL(TONEWIRE_LIVE_ERR_DEVICE, 0);
    tonewire_limiter_init(&live->limiter, live->sample_rate, -1.f, 80.f);

    /* One buffer per input channel, non-interleaved, as the format below asks for. */
    live->in_list = calloc(1, offsetof(AudioBufferList, mBuffers) +
                                  sizeof(AudioBuffer) * (size_t)live->in_channels);
    live->in_storage = calloc((size_t)live->in_channels * LIVE_MAX_FRAMES, sizeof(float));
    if (!live->in_list || !live->in_storage) FAIL(TONEWIRE_LIVE_ERR_ALLOC, 0);
    live->in_list->mNumberBuffers = (UInt32)live->in_channels;
    for (int i = 0; i < live->in_channels; i++) {
        live->in_list->mBuffers[i].mNumberChannels = 1;
        live->in_list->mBuffers[i].mData = live->in_storage + (size_t)i * LIVE_MAX_FRAMES;
        live->in_list->mBuffers[i].mDataByteSize = LIVE_MAX_FRAMES * sizeof(float);
    }

    OSStatus err;
    const UInt32 on = 1, off = 0, max_frames = LIVE_MAX_FRAMES;
    /* Stereo out when the device has it; the guitar goes to both sides. */
    const int out_ch = live->out_channels >= 2 ? 2 : 1;
    const AudioStreamBasicDescription in_fmt = float_format(live->sample_rate, live->in_channels);
    const AudioStreamBasicDescription out_fmt = float_format(live->sample_rate, out_ch);

    /* -- Input unit (and output too, when it is one device). -- */
    live->in_unit = new_hal_unit();
    if (!live->in_unit) FAIL(TONEWIRE_LIVE_ERR_COMPONENT, 0);

    err = AudioUnitSetProperty(live->in_unit, kAudioOutputUnitProperty_EnableIO,
                               kAudioUnitScope_Input, 1, &on, sizeof on);
    if (err) FAIL(TONEWIRE_LIVE_ERR_ENABLE_IO, err);
    err = AudioUnitSetProperty(live->in_unit, kAudioOutputUnitProperty_EnableIO,
                               kAudioUnitScope_Output, 0, duplex ? &on : &off, sizeof on);
    if (err) FAIL(TONEWIRE_LIVE_ERR_ENABLE_IO, err);

    AudioObjectID dev = io_device;
    err = AudioUnitSetProperty(live->in_unit, kAudioOutputUnitProperty_CurrentDevice,
                               kAudioUnitScope_Global, 0, &dev, sizeof dev);
    if (err) FAIL(TONEWIRE_LIVE_ERR_DEVICE, err);

    AudioUnitSetProperty(live->in_unit, kAudioUnitProperty_MaximumFramesPerSlice,
                         kAudioUnitScope_Global, 0, &max_frames, sizeof max_frames);

    /* What the input hands us: the device's rate (AUHAL does not resample input). */
    err = AudioUnitSetProperty(live->in_unit, kAudioUnitProperty_StreamFormat,
                               kAudioUnitScope_Output, 1, &in_fmt, sizeof in_fmt);
    if (err) FAIL(TONEWIRE_LIVE_ERR_FORMAT, err);

    if (duplex) {
        err = AudioUnitSetProperty(live->in_unit, kAudioUnitProperty_StreamFormat,
                                   kAudioUnitScope_Input, 0, &out_fmt, sizeof out_fmt);
        if (err) FAIL(TONEWIRE_LIVE_ERR_FORMAT, err);
        if (live->aggregate) {
            /* The aggregate's outputs are the input device's, then the output device's:
             * send our channels to the latter and nothing to the interface's. */
            const int total = channel_count(live->aggregate, kAudioObjectPropertyScopeOutput);
            SInt32 map[64];
            const int n = total < 64 ? total : 64;
            for (int i = 0; i < n; i++) map[i] = -1;
            for (int c = 0; c < out_ch && live->out_offset + c < n; c++) map[live->out_offset + c] = c;
            err = AudioUnitSetProperty(live->in_unit, kAudioOutputUnitProperty_ChannelMap,
                                       kAudioUnitScope_Output, 0, map, (UInt32)(n * sizeof(SInt32)));
            if (err) FAIL(TONEWIRE_LIVE_ERR_FORMAT, err);
        }
        AURenderCallbackStruct cb = {render_same_device, live};
        err = AudioUnitSetProperty(live->in_unit, kAudioUnitProperty_SetRenderCallback,
                                   kAudioUnitScope_Input, 0, &cb, sizeof cb);
        if (err) FAIL(TONEWIRE_LIVE_ERR_CALLBACK, err);
    } else {
        AURenderCallbackStruct cb = {input_ready, live};
        err = AudioUnitSetProperty(live->in_unit, kAudioOutputUnitProperty_SetInputCallback,
                                   kAudioUnitScope_Global, 0, &cb, sizeof cb);
        if (err) FAIL(TONEWIRE_LIVE_ERR_CALLBACK, err);
    }

    err = AudioUnitInitialize(live->in_unit);
    if (err) FAIL(TONEWIRE_LIVE_ERR_INIT, err);

    /* -- Separate output unit. -- */
    if (!duplex) {
        live->out_unit = new_hal_unit();
        if (!live->out_unit) FAIL(TONEWIRE_LIVE_ERR_COMPONENT, 0);
        AudioObjectID out_dev = output_device;
        err = AudioUnitSetProperty(live->out_unit, kAudioOutputUnitProperty_CurrentDevice,
                                   kAudioUnitScope_Global, 0, &out_dev, sizeof out_dev);
        if (err) FAIL(TONEWIRE_LIVE_ERR_DEVICE, err);
        AudioUnitSetProperty(live->out_unit, kAudioUnitProperty_MaximumFramesPerSlice,
                             kAudioUnitScope_Global, 0, &max_frames, sizeof max_frames);
        /* Fed at the input's rate; the output unit converts to its device's. */
        err = AudioUnitSetProperty(live->out_unit, kAudioUnitProperty_StreamFormat,
                                   kAudioUnitScope_Input, 0, &out_fmt, sizeof out_fmt);
        if (err) FAIL(TONEWIRE_LIVE_ERR_FORMAT, err);
        AURenderCallbackStruct cb = {render_from_ring, live};
        err = AudioUnitSetProperty(live->out_unit, kAudioUnitProperty_SetRenderCallback,
                                   kAudioUnitScope_Input, 0, &cb, sizeof cb);
        if (err) FAIL(TONEWIRE_LIVE_ERR_CALLBACK, err);
        err = AudioUnitInitialize(live->out_unit);
        if (err) FAIL(TONEWIRE_LIVE_ERR_INIT, err);

        /* Two blocks of the larger side: enough to ride out the clocks' jitter. */
        uint32_t out_frames = get_u32(output_device, kAudioDevicePropertyBufferFrameSize,
                                      kAudioObjectPropertyScopeGlobal, 512);
        uint32_t larger = (uint32_t)live->buffer_frames > out_frames ? (uint32_t)live->buffer_frames : out_frames;
        live->ring_target = larger * 2;
        if (live->ring_target * 4 > RING_CAPACITY) live->ring_target = RING_CAPACITY / 4;
    }

    if (live->out_unit) {
        err = AudioOutputUnitStart(live->out_unit);
        if (err) FAIL(TONEWIRE_LIVE_ERR_START, err);
    }
    err = AudioOutputUnitStart(live->in_unit);
    if (err) FAIL(TONEWIRE_LIVE_ERR_START, err);

    return live;
}

tonewire_live *tonewire_live_open(uint32_t input_device, int input_channel,
                              uint32_t output_device, int buffer_frames,
                              double sample_rate, int *stage, int *status) {
    int ignored_stage, ignored_status;
    if (!stage) stage = &ignored_stage;
    if (!status) status = &ignored_status;
    if (input_device != output_device) {
        tonewire_live *live = open_route(input_device, input_channel, output_device, buffer_frames,
                                       sample_rate, 1, stage, status);
        if (live) return live;
        /* No aggregate (or it would not run): fall back to two units and a ring. */
    }
    return open_route(input_device, input_channel, output_device, buffer_frames,
                      sample_rate, 0, stage, status);
}

int tonewire_live_uses_aggregate(tonewire_live *live) { return live && live->aggregate; }

/* ---- Control ----------------------------------------------------------------------- */

void tonewire_live_set_input_gain(tonewire_live *live, float linear) {
    if (live) atomic_store(&live->in_gain, float_bits(linear < 0 ? 0 : linear));
}

void tonewire_live_set_output_gain(tonewire_live *live, float linear) {
    if (live) atomic_store(&live->out_gain, float_bits(linear < 0 ? 0 : linear));
}

void tonewire_live_set_monitor(tonewire_live *live, int on) {
    if (live) atomic_store(&live->monitor, on ? 1 : 0);
}

void tonewire_live_set_input_stereo(tonewire_live *live, int stereo) {
    if (live) atomic_store(&live->stereo, stereo ? 1 : 0);
}

void tonewire_live_set_input_channel(tonewire_live *live, int channel) {
    if (live && channel >= 0 && channel < live->in_channels) atomic_store(&live->channel, channel);
}

float tonewire_live_input_peak(tonewire_live *live) {
    return live ? bits_float(atomic_exchange(&live->in_peak, 0)) : 0.f;
}

float tonewire_live_output_peak(tonewire_live *live) {
    return live ? bits_float(atomic_exchange(&live->out_peak, 0)) : 0.f;
}

float tonewire_live_limiting_db(tonewire_live *live) {
    return live ? bits_float(atomic_exchange(&live->limit_db, 0)) : 0.f;
}

int tonewire_live_clips(tonewire_live *live) { return live ? atomic_load(&live->clips) : 0; }
int tonewire_live_xruns(tonewire_live *live) { return live ? atomic_load(&live->xruns) : 0; }
double tonewire_live_sample_rate(tonewire_live *live) { return live ? live->sample_rate : 0; }
int tonewire_live_buffer_frames(tonewire_live *live) { return live ? live->buffer_frames : 0; }

double tonewire_live_latency_ms(tonewire_live *live) {
    if (!live || live->sample_rate <= 0) return 0;
    uint32_t frames;
    if (live->aggregate) {
        /* The aggregate reports both sides (its input safety offset includes the drift
         * resampler), but its first output stream is the interface's, not the one we
         * play on: take that stream's latency from the output device itself. */
        frames = side_latency(live->aggregate, kAudioObjectPropertyScopeInput) +
                 device_side_latency(live->aggregate, kAudioObjectPropertyScopeOutput) +
                 stream_latency(live->out_device, kAudioObjectPropertyScopeOutput);
    } else {
        frames = side_latency(live->in_device, kAudioObjectPropertyScopeInput) +
                 side_latency(live->out_device, kAudioObjectPropertyScopeOutput) +
                 live->ring_target;
    }
    return frames * 1000.0 / live->sample_rate;
}

int tonewire_live_is_alive(tonewire_live *live) {
    return live && device_alive(live->in_device) && device_alive(live->out_device);
}

int tonewire_live_read_tap(tonewire_live *live, float *dst, int capacity) {
    if (!live || !dst || capacity <= 0) return 0;
    const uint32_t w = atomic_load_explicit(&live->tap_write, memory_order_acquire);
    uint32_t r = atomic_load_explicit(&live->tap_read, memory_order_relaxed);
    /* Fell more than a ring behind: what is left there has already been overwritten. */
    if (w - r > TAP_CAPACITY) r = w - TAP_CAPACITY;
    uint32_t n = w - r;
    if (n > (uint32_t)capacity) n = (uint32_t)capacity;
    for (uint32_t i = 0; i < n; i++) dst[i] = live->tap[(r + i) & (TAP_CAPACITY - 1)];
    atomic_store_explicit(&live->tap_read, r + n, memory_order_release);
    return (int)n;
}

/* ---- The chain ------------------------------------------------------------------------ */

/*
 * Frees a model the audio thread may still be holding, once it provably is not.
 *
 * The swap in set_slot is sequentially consistent, and so is pull_input's store of
 * in_callback before it loads a slot. So if in_callback reads 0 after the swap, any
 * callback that starts later loads the new model. If it reads 1, the callback running now
 * may hold the old one, and is done with it once the epoch moves. Should the audio thread
 * stall for a whole second, the model is leaked rather than freed under it.
 */
static int wait_until_unused(tonewire_live *live) {
    if (atomic_load(&live->in_callback)) {
        const uint32_t epoch = atomic_load(&live->epoch);
        int waited = 0;
        while (atomic_load(&live->in_callback) && atomic_load(&live->epoch) == epoch) {
            if (++waited > 1000) return 0; /* leak: see above */
            usleep(1000);
        }
    }
    return 1;
}

static void retire(tonewire_live *live, live_model *old) {
    if (!old || !wait_until_unused(live)) return;
    tonewire_nam_free(old->model);
    free(old);
}

/* The same for a pedal: the audio thread loads pedals in the same callback as models. */
static void retire_pedal(tonewire_live *live, live_pedal *old) {
    if (!old || !wait_until_unused(live)) return;
    tonewire_effect_destroy(old->effect);
    free(old);
}

int tonewire_live_set_slot(tonewire_live *live, int slot, const char *path, char *error, int error_capacity) {
    if (!live || slot < 0 || slot >= TONEWIRE_LIVE_SLOTS) return -1;
    live_model *next = NULL;
    if (path && path[0]) {
        tonewire_nam *model = tonewire_nam_load(path, live->sample_rate, LIVE_MAX_FRAMES, error, error_capacity);
        if (!model) return -1;
        next = calloc(1, sizeof *next);
        if (!next) {
            tonewire_nam_free(model);
            return -1;
        }
        next->model = model;
        next->normalize = tonewire_nam_normalizing_gain(model);
    }
    live_model *old = atomic_exchange(&live->slot[slot], next);
    retire(live, old);
    return 0;
}

void tonewire_live_set_slot_bypass(tonewire_live *live, int slot, int bypass) {
    if (live && slot >= 0 && slot < TONEWIRE_LIVE_SLOTS) atomic_store(&live->slot_bypass[slot], bypass ? 1 : 0);
}

int tonewire_live_slot_info(tonewire_live *live, int slot, double *expected_rate, int *rate_ok,
                          int *impulse_response) {
    if (!live || slot < 0 || slot >= TONEWIRE_LIVE_SLOTS) return 0;
    /* Read on the control thread, which is the only one that swaps: the model cannot be
     * freed while this looks at it. */
    live_model *m = atomic_load(&live->slot[slot]);
    if (!m) return 0;
    if (expected_rate) *expected_rate = tonewire_nam_expected_rate(m->model);
    if (rate_ok) *rate_ok = tonewire_nam_rate_ok(m->model);
    if (impulse_response) *impulse_response = tonewire_nam_is_impulse_response(m->model);
    return 1;
}

float tonewire_live_dsp_load(tonewire_live *live) {
    return live ? bits_float(atomic_exchange(&live->dsp_load, 0)) : 0.f;
}

/* ---- Pedals ----------------------------------------------------------------------- */

static int valid_pedal(tonewire_live *live, int pedal) {
    return live && pedal >= 0 && pedal < TONEWIRE_LIVE_PEDALS;
}

/* Publishes `effect` (or nothing, when NULL) in `pedal`, and frees what was there. */
static int install_pedal(tonewire_live *live, int pedal, tonewire_effect *effect, int position) {
    live_pedal *next = NULL;
    if (effect) {
        next = calloc(1, sizeof *next);
        if (!next) {
            tonewire_effect_destroy(effect);
            return -1;
        }
        next->effect = effect;
        next->position = position == TONEWIRE_LIVE_POST ? TONEWIRE_LIVE_POST : TONEWIRE_LIVE_PRE;
        next->generation = ++live->pedal_generation;
    }
    live_pedal *old = atomic_exchange(&live->pedal[pedal], next);
    retire_pedal(live, old);
    return 0;
}

int tonewire_live_set_pedal(tonewire_live *live, int pedal, int type, int position,
                          const float *params, int param_count) {
    if (!valid_pedal(live, pedal)) return -1;
    if (type == 0) return install_pedal(live, pedal, NULL, position);
    tonewire_effect *effect = tonewire_effect_create(type, live->sample_rate);
    if (!effect) return -1;
    /* Not yet shared with the audio thread: safe to set directly, and the pedal's first
     * block already plays with the player's settings. */
    for (int i = 0; params && i < param_count; i++) tonewire_effect_set_param(effect, i, params[i]);
    tonewire_effect_reset(effect);
    return install_pedal(live, pedal, effect, position);
}

int tonewire_live_set_pedal_plugin(tonewire_live *live, int pedal, const char *plugin_id, int position,
                                 char *error, int error_capacity) {
    if (error && error_capacity > 0) error[0] = 0;
    if (!valid_pedal(live, pedal)) return -1;
    if (!plugin_id || !plugin_id[0]) return install_pedal(live, pedal, NULL, position);
    tonewire_effect *effect = tonewire_clap_create(plugin_id, live->sample_rate, LIVE_MAX_FRAMES);
    if (!effect) {
        if (error && error_capacity > 0) {
            snprintf(error, (size_t)error_capacity, "CLAP plugin %s could not be found, created or activated", plugin_id);
        }
        return -1;
    }
    return install_pedal(live, pedal, effect, position);
}

void tonewire_live_set_pedal_param(tonewire_live *live, int pedal, int param, float value) {
    if (!valid_pedal(live, pedal)) return;
    /* Read on the control thread, the only one that replaces pedals. */
    live_pedal *p = atomic_load(&live->pedal[pedal]);
    if (!p) return;
    const uint32_t w = atomic_load_explicit(&live->params_write, memory_order_relaxed);
    const uint32_t r = atomic_load_explicit(&live->params_read, memory_order_acquire);
    /* Full: the audio thread is not running (or a knob is being spun faster than blocks
     * go by). Dropping is safe; the next change carries the latest value. */
    if (w - r >= PARAM_QUEUE) return;
    live->params[w & (PARAM_QUEUE - 1)] = (live_param){pedal, p->generation, param, value};
    atomic_store_explicit(&live->params_write, w + 1, memory_order_release);
}

void tonewire_live_set_pedal_bypass(tonewire_live *live, int pedal, int bypass) {
    if (valid_pedal(live, pedal)) atomic_store(&live->pedal_bypass[pedal], bypass ? 1 : 0);
}

int tonewire_live_pedal_type(tonewire_live *live, int pedal) {
    if (!valid_pedal(live, pedal)) return 0;
    live_pedal *p = atomic_load(&live->pedal[pedal]);
    return p ? p->effect->type : 0;
}

int tonewire_live_pedal_param_count(tonewire_live *live, int pedal) {
    if (!valid_pedal(live, pedal)) return 0;
    live_pedal *p = atomic_load(&live->pedal[pedal]);
    return p ? (int)tonewire_clap_param_count(p->effect) : 0;
}

int tonewire_live_pedal_param_info(tonewire_live *live, int pedal, int index, uint32_t *id, char *name,
                                 double *min, double *max, double *default_value) {
    if (!valid_pedal(live, pedal) || index < 0) return -1;
    live_pedal *p = atomic_load(&live->pedal[pedal]);
    if (!p) return -1;
    return tonewire_clap_param_info(p->effect, (uint32_t)index, id, name, min, max, default_value);
}
