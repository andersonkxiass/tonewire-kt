// SPDX-License-Identifier: MIT
/*
 * tonewire_audio — the desktop audio engine.
 *
 * Why this exists: rendering used to run on a JVM thread pulling FluidSynth and writing
 * to a SourceDataLine. That works, but a JVM thread can never be real-time — it stops at
 * GC safepoints, at biased-lock revocation, at deoptimisation — and a stop-the-world
 * pause against a millisecond-scale audio budget is an audible dropout. So the render
 * callback lives here, in C, on the thread CoreAudio gives us, and the JVM only ever
 * touches the control path (open, set a fader, read a meter).
 *
 * The engine owns: the output device, the call into FluidSynth, and the mix bus. A JVM
 * app can keep a portable mixer of its own as the fallback where no native build exists.
 *
 * It deliberately does *not* link FluidSynth. The caller passes the synth handle and the
 * address of fluid_synth_process, so this file has no dependency beyond the macOS
 * frameworks and cannot break when the bundled FluidSynth is rebuilt.
 *
 * Build: native/build-tonewire-macos.sh
 */

#include "tonewire_engine.h"
#include "tonewire_bridge.h"
#include "tonewire_clap.h"
#include "tonewire_vst3.h"
#include "tonewire_effects.h"

#include <AudioToolbox/AudioToolbox.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define TONEWIRE_MAX_STRIPS 32
#define TONEWIRE_MAX_FX_PAIRS 8

/* Output buses one instrument can spread across the mixer. Matches the CLAP host's cap. */
#define TONEWIRE_MAX_OUT_PAIRS 16
/* Power of two — the ring masks rather than divides. Holds far more than a lookahead
 * window ever needs; a dense orchestral bar is a few hundred events. */
#define TONEWIRE_QUEUE_CAPACITY 4096
#define TONEWIRE_QUEUE_MASK (TONEWIRE_QUEUE_CAPACITY - 1)

/* Insert slots per strip, and on the master bus. Four is the usual working number
 * before anyone reaches for a bus. */
#define TONEWIRE_INSERT_SLOTS 4
/* Commands and retired effects in flight between the control and audio threads. */
#define TONEWIRE_COMMAND_CAPACITY 256
#define TONEWIRE_COMMAND_MASK (TONEWIRE_COMMAND_CAPACITY - 1)

enum {
    TONEWIRE_CMD_SET_INSERT = 0,
    TONEWIRE_CMD_SET_PARAM = 1,
    TONEWIRE_CMD_SET_INSTRUMENT = 2,
    TONEWIRE_CMD_ALL_NOTES_OFF = 3
};

typedef struct {
    int type;
    int chain;
    int slot;
    int param;
    float value;
    tonewire_effect *effect;
} tonewire_command;

/* All passed in rather than linked — see file header. */
typedef int (*fluid_process_fn)(void *synth, int len, int nfx, float *fx[],
                                int nout, float *out[]);
typedef int (*fluid_noteon_fn)(void *synth, int chan, int key, int vel);
typedef int (*fluid_noteoff_fn)(void *synth, int chan, int key);
typedef int (*fluid_cc_fn)(void *synth, int chan, int ctrl, int val);
typedef int (*fluid_bend_fn)(void *synth, int chan, int val);
typedef int (*fluid_allnotesoff_fn)(void *synth, int chan);

/* Packed MIDI, mirroring ScheduledMidi: type(8) | channel(8) | data1(8) | data2(8). */
enum {
    TONEWIRE_NOTE_OFF = 0,
    TONEWIRE_NOTE_ON = 1,
    TONEWIRE_CONTROL_CHANGE = 2,
    TONEWIRE_PITCH_BEND = 3,
    TONEWIRE_ALL_NOTES_OFF = 4
};

typedef struct {
    void *synth;
    fluid_process_fn process;
    fluid_noteon_fn noteon;
    fluid_noteoff_fn noteoff;
    fluid_cc_fn cc;
    fluid_bend_fn pitch_bend;
    fluid_allnotesoff_fn all_notes_off;

    /*
     * Two counts, deliberately separate.
     *
     * `channels` is one strip per MIDI channel: what the synth fills, what notes are
     * addressed to, what an instrument can be put on. `strips` is everything the mixer
     * carries, which is those plus a pool the extra output buses of a multi-output
     * instrument are allocated from. The master insert chain sits at [strips], so that
     * index has to be fixed at creation rather than moving as buses come and go.
     */
    int channels;
    int strips;
    int fx_pairs;
    int capacity; /* frames each scratch buffer can hold */

    /*
     * Which strip each of an instrument's output buses renders to.
     *
     * bus_strip[c][0] is always c — a multi-output instrument's main bus stays on its own
     * channel, so a song sounds the same whether or not the extras were claimed. The rest
     * point into the pool above `channels`, or -1 where nothing was free.
     */
    int bus_strip[TONEWIRE_MAX_STRIPS][TONEWIRE_MAX_OUT_PAIRS];
    int bus_count[TONEWIRE_MAX_STRIPS];

    /* Single-producer (the transport) / single-consumer (the audio thread) event ring.
     * The producer owns head, the consumer owns tail, and the two atomics publish each
     * side's writes. The audio thread never takes the producer's lock. */
    int64_t q_time[TONEWIRE_QUEUE_CAPACITY];
    int32_t q_msg[TONEWIRE_QUEUE_CAPACITY];
    _Atomic uint64_t q_head;
    _Atomic uint64_t q_tail;
    pthread_mutex_t producer_lock;

    _Atomic int64_t frames_rendered;
    _Atomic int64_t late_events;

    /* Insert chains, indexed [0, strips) per strip and [strips] for the master bus.
     * Owned by the audio thread: every mutation arrives as a command and is applied
     * there, so the pointers themselves never need to be atomic. */
    tonewire_effect *inserts[TONEWIRE_MAX_STRIPS + 1][TONEWIRE_INSERT_SLOTS];

    /* An instrument plugin per strip. Where one is present it *replaces* the synth for
     * that MIDI channel: notes are routed to it and it fills the channel's stem. */
    tonewire_effect *instruments[TONEWIRE_MAX_STRIPS];

    tonewire_command commands[TONEWIRE_COMMAND_CAPACITY];
    _Atomic uint64_t cmd_head;
    _Atomic uint64_t cmd_tail;

    /* Effects displaced by a command. The audio thread hands them back rather than
     * calling free() under a deadline; the control thread drains and destroys. */
    tonewire_effect *garbage[TONEWIRE_COMMAND_CAPACITY];
    _Atomic uint64_t garbage_head;
    _Atomic uint64_t garbage_tail;

    float *dry_storage;
    float *fx_storage;
    float **dry;  /* strips * 2 planar pointers, left/right interleaved by index */
    float **fx;   /* fx_pairs * 2 */

    _Atomic float gain[TONEWIRE_MAX_STRIPS];
    _Atomic float pan[TONEWIRE_MAX_STRIPS];
    _Atomic int muted[TONEWIRE_MAX_STRIPS];
    _Atomic int soloed[TONEWIRE_MAX_STRIPS];
    _Atomic int any_solo;
    _Atomic float master_gain;

    _Atomic float peak[TONEWIRE_MAX_STRIPS];
    _Atomic float master_peak;

    /* Observed in the render callback, read by the control side for a latency estimate. */
    _Atomic int last_block_frames;
    _Atomic int xruns;

    AudioUnit unit;
    double sample_rate;
    int running;
} tonewire_engine;

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

/* ---- event ring, consumer side (audio thread) -------------------------- */

/* Sample time of the next event, or INT64_MAX when the queue is empty. */
static int64_t queue_peek_time(tonewire_engine *e) {
    const uint64_t tail = atomic_load_explicit(&e->q_tail, memory_order_relaxed);
    const uint64_t head = atomic_load_explicit(&e->q_head, memory_order_acquire);
    if (head == tail) return INT64_MAX;
    return e->q_time[tail & TONEWIRE_QUEUE_MASK];
}

static int32_t queue_poll(tonewire_engine *e) {
    const uint64_t tail = atomic_load_explicit(&e->q_tail, memory_order_relaxed);
    const int32_t msg = e->q_msg[tail & TONEWIRE_QUEUE_MASK];
    atomic_store_explicit(&e->q_tail, tail + 1, memory_order_release);
    return msg;
}

/* Apply one packed message to the synth. Real-time context. */
static void apply_message(tonewire_engine *e, int32_t msg) {
    const int type = (msg >> 24) & 0xFF;
    const int chan = (msg >> 16) & 0xFF;
    const int d1 = (msg >> 8) & 0xFF;
    const int d2 = msg & 0xFF;

    /* A strip with an instrument plugin takes that channel's events instead of the
     * synth, which is what makes it the channel's instrument rather than an extra layer
     * on top of one. The synth has nothing audible left for the channel, so there is
     * nothing to keep in sync. */
    if (chan >= 0 && chan < e->channels && e->instruments[chan]) {
        tonewire_effect *instrument = e->instruments[chan];

        /* A plugin in another process takes the message as it is packed and unpacks it
         * over there; one hosted here is called directly. Everything else about them is
         * identical, which is what the shared vtable is for. */
        if (instrument->type == TONEWIRE_EFFECT_BRIDGE) {
            tonewire_bridge_queue_midi(instrument, msg);
            return;
        }

        if (instrument->type == TONEWIRE_EFFECT_VST3) {
            switch (type) {
                case TONEWIRE_NOTE_ON: tonewire_vst3_note_on(instrument, chan, d1, d2); return;
                case TONEWIRE_NOTE_OFF: tonewire_vst3_note_off(instrument, chan, d1); return;
                case TONEWIRE_PITCH_BEND: tonewire_vst3_pitch_bend(instrument, d1 | (d2 << 7)); return;
                default: return;
            }
        }

        switch (type) {
            case TONEWIRE_NOTE_ON:
                tonewire_clap_note_on(instrument, chan, d1, d2);
                return;
            case TONEWIRE_NOTE_OFF:
                tonewire_clap_note_off(instrument, chan, d1);
                return;
            case TONEWIRE_ALL_NOTES_OFF:
                tonewire_clap_all_notes_off(instrument, chan);
                return;
            case TONEWIRE_PITCH_BEND:
                tonewire_clap_pitch_bend(instrument, chan, d1 | (d2 << 7));
                return;
            case TONEWIRE_CONTROL_CHANGE:
                /* Includes the RPN that sets the bend range, so this is not optional if
                 * the written bends are to arrive at the right depth. */
                tonewire_clap_control_change(instrument, chan, d1, d2);
                return;
            default:
                break;
        }
    }

    switch (type) {
        case TONEWIRE_NOTE_ON:
            if (e->noteon) e->noteon(e->synth, chan, d1, d2);
            break;
        case TONEWIRE_NOTE_OFF:
            if (e->noteoff) e->noteoff(e->synth, chan, d1);
            break;
        case TONEWIRE_CONTROL_CHANGE:
            if (e->cc) e->cc(e->synth, chan, d1, d2);
            break;
        case TONEWIRE_PITCH_BEND:
            if (e->pitch_bend) e->pitch_bend(e->synth, chan, d1 | (d2 << 7));
            break;
        case TONEWIRE_ALL_NOTES_OFF:
            if (e->all_notes_off) e->all_notes_off(e->synth, chan);
            break;
        default:
            break;
    }
}

/* ---- insert commands --------------------------------------------------- */

/* Hand a displaced effect back to the control thread to destroy. */
/*
 * Give a channel's instrument a strip for each of its output buses.
 *
 * Bus 0 stays on the channel itself, so a multi-output instrument sounds the same as a
 * stereo one until its extra buses are looked at — nothing moves out from under a song
 * that was mixed before the buses existed. The rest are taken from the pool above the
 * channels, skipping any another instrument already holds.
 *
 * Audio thread, as part of applying the command that installed the instrument: the bus map
 * is read by the render loop and must not change underneath it.
 */
static void assign_buses(tonewire_engine *e, int channel) {
    tonewire_effect *instrument = e->instruments[channel];
    e->bus_strip[channel][0] = channel;
    e->bus_count[channel] = instrument ? 1 : 0;
    if (!instrument) return;

    int wanted = tonewire_effect_output_pairs(instrument);
    if (wanted > TONEWIRE_MAX_OUT_PAIRS) wanted = TONEWIRE_MAX_OUT_PAIRS;

    for (int bus = 1; bus < wanted; bus++) {
        int found = -1;
        for (int strip = e->channels; strip < e->strips && found < 0; strip++) {
            int taken = 0;
            for (int c = 0; c < e->channels && !taken; c++) {
                for (int b = 1; b < e->bus_count[c]; b++) {
                    if (e->bus_strip[c][b] == strip) { taken = 1; break; }
                }
            }
            if (!taken) found = strip;
        }
        /* Out of strips: the plugin still renders this bus, into its own scratch, and it
         * is dropped. Better than refusing to load an instrument over a mixer that is
         * merely full. */
        if (found < 0) break;
        e->bus_strip[channel][e->bus_count[channel]++] = found;
    }
}

static void garbage_push(tonewire_engine *e, tonewire_effect *effect) {
    if (!effect) return;
    const uint64_t head = atomic_load_explicit(&e->garbage_head, memory_order_relaxed);
    const uint64_t tail = atomic_load_explicit(&e->garbage_tail, memory_order_acquire);
    if (head - tail >= TONEWIRE_COMMAND_CAPACITY) {
        /* The control thread has not drained in a very long time. Freeing here is a
         * real-time sin, but a small free beats leaking or dropping the user's edit,
         * and reaching this at all takes hundreds of un-drained changes. */
        tonewire_effect_destroy(effect);
        return;
    }
    e->garbage[head & TONEWIRE_COMMAND_MASK] = effect;
    atomic_store_explicit(&e->garbage_head, head + 1, memory_order_release);
}

/*
 * Apply everything the control thread has queued. Runs once per block, before any audio
 * is produced, so a chain never changes underneath the mixer mid-block.
 */
static void apply_commands(tonewire_engine *e) {
    uint64_t tail = atomic_load_explicit(&e->cmd_tail, memory_order_relaxed);
    const uint64_t head = atomic_load_explicit(&e->cmd_head, memory_order_acquire);

    while (tail != head) {
        const tonewire_command *cmd = &e->commands[tail & TONEWIRE_COMMAND_MASK];
        if (cmd->type == TONEWIRE_CMD_ALL_NOTES_OFF) {
            /* Applied here rather than by the caller: an instrument's event queue is the
             * audio thread's, and the control thread must not write into it. */
            for (int s = 0; s < e->channels; s++) {
                if ((cmd->chain < 0 || cmd->chain == s) && e->instruments[s]) {
                    tonewire_clap_all_notes_off(e->instruments[s], s);
                }
            }
        } else if (cmd->type == TONEWIRE_CMD_SET_INSTRUMENT) {
            if (cmd->chain >= 0 && cmd->chain < e->channels) {
                tonewire_effect *displaced = e->instruments[cmd->chain];
                e->instruments[cmd->chain] = cmd->effect;
                assign_buses(e, cmd->chain);
                garbage_push(e, displaced);
            } else {
                garbage_push(e, cmd->effect);
            }
        } else if (cmd->chain >= 0 && cmd->chain <= e->strips &&
            cmd->slot >= 0 && cmd->slot < TONEWIRE_INSERT_SLOTS) {
            if (cmd->type == TONEWIRE_CMD_SET_INSERT) {
                tonewire_effect *displaced = e->inserts[cmd->chain][cmd->slot];
                e->inserts[cmd->chain][cmd->slot] = cmd->effect;
                garbage_push(e, displaced);
            } else if (cmd->type == TONEWIRE_CMD_SET_PARAM) {
                tonewire_effect_set_param(e->inserts[cmd->chain][cmd->slot], cmd->param, cmd->value);
            }
        } else if (cmd->type == TONEWIRE_CMD_SET_INSERT) {
            garbage_push(e, cmd->effect);
        }
        tail++;
    }
    atomic_store_explicit(&e->cmd_tail, tail, memory_order_release);
}

/* Run a chain's inserts over one stereo block, in slot order. */
static void apply_inserts(tonewire_engine *e, int chain, float *left, float *right, int frames) {
    for (int slot = 0; slot < TONEWIRE_INSERT_SLOTS; slot++) {
        tonewire_effect *effect = e->inserts[chain][slot];
        if (effect) tonewire_effect_process(effect, left, right, frames);
    }
}

/*
 * Render `frames` samples of every stem starting `offset` samples into the block, by
 * handing FluidSynth pointers into the middle of the scratch buffers. Rendering a slice
 * rather than the whole block is what lets events land inside it.
 */
static int render_chunk(tonewire_engine *e, int offset, int frames) {
    float *out_sub[TONEWIRE_MAX_STRIPS * 2];
    float *fx_sub[TONEWIRE_MAX_FX_PAIRS * 2];

    for (int i = 0; i < e->strips * 2; i++) out_sub[i] = e->dry[i] + offset;
    for (int i = 0; i < e->fx_pairs * 2; i++) fx_sub[i] = e->fx[i] + offset;

    /* Only the channel strips are the synth's; the pool above them belongs to plugin
     * buses, and the synth knows nothing about it. */
    const int status = e->process(e->synth, frames, e->fx_pairs * 2,
                                  e->fx_pairs > 0 ? fx_sub : NULL, e->channels * 2, out_sub);
    if (status != 0) return status;

    /* Strips in the pool are only ever written by an instrument that claimed them. One
     * that has just been let go would otherwise repeat its last block for ever. */
    for (int s = e->channels; s < e->strips; s++) {
        memset(out_sub[s * 2], 0, (size_t)frames * sizeof(float));
        memset(out_sub[s * 2 + 1], 0, (size_t)frames * sizeof(float));
    }

    /* Instruments fill their own stem, over the silence the synth left there — its notes
     * went to the plugin instead, so it has nothing to say for that channel. */
    for (int s = 0; s < e->channels; s++) {
        tonewire_effect *instrument = e->instruments[s];
        if (!instrument) continue;

        const int buses = e->bus_count[s];
        if (buses <= 1) {
            tonewire_effect_process(instrument, out_sub[s * 2], out_sub[s * 2 + 1], frames);
            continue;
        }

        /* Gather the destinations. Every bus counted here has a strip: allocation stops
         * when the pool runs out, and the buses beyond that render into the plugin host's
         * own scratch and are discarded — which is exactly what it does for a caller that
         * asks for fewer buses than the plugin offers. */
        float *outs[TONEWIRE_MAX_OUT_PAIRS * 2];
        for (int b = 0; b < buses; b++) {
            const int strip = e->bus_strip[s][b];
            outs[b * 2] = out_sub[strip * 2];
            outs[b * 2 + 1] = out_sub[strip * 2 + 1];
        }
        tonewire_effect_process_multi(instrument, outs, buses, frames);
    }
    return 0;
}

/*
 * Walk the block, splitting it wherever a scheduled event falls so the event is applied
 * after exactly the right number of frames. A direct port of TimelineRenderer; keep the
 * two in step.
 */
static int render_timeline(tonewire_engine *e, int frames) {
    const int64_t start = atomic_load_explicit(&e->frames_rendered, memory_order_relaxed);
    int done = 0;

    while (done < frames) {
        const int64_t next = queue_peek_time(e);
        if (next >= start + frames) break;

        int64_t target = next;
        if (next < start + done) {
            /* The producer stalled and this event's moment has passed. Apply it at the
             * earliest sample still available rather than drop it, and count it so the
             * stall is visible. */
            atomic_fetch_add_explicit(&e->late_events, 1, memory_order_relaxed);
            target = start + done;
        }

        const int chunk = (int)(target - (start + done));
        if (chunk > 0) {
            if (render_chunk(e, done, chunk) != 0) return -1;
            done += chunk;
        }

        const int64_t position = start + done;
        while (queue_peek_time(e) <= position) apply_message(e, queue_poll(e));
    }

    if (done < frames && render_chunk(e, done, frames - done) != 0) return -1;

    atomic_store_explicit(&e->frames_rendered, start + frames, memory_order_relaxed);
    return 0;
}

/*
 * Render one block: the synth, the instruments, the inserts, the faders, the master.
 *
 * Written for a real-time context, and still held to it even when called offline: no
 * allocation, no locks, no logging, no calls that could page. Parameters are read through
 * relaxed atomics — a fader change lands on the next block, which is the right
 * granularity.
 *
 * `stems`, when given, receives each strip's own contribution after its inserts, fader and
 * pan — the same signal that is being summed into the master, captured on the way past. So
 * the stems add up to the mix rather than merely resembling it, which is the only property
 * that makes them worth handing to another DAW.
 *
 * Called from the device callback, and from the offline exporter with no device at all.
 */
static void render_block(tonewire_engine *e, float *out_l, float *out_r, int frames,
                         float *const *stems, float *fx_l, float *fx_r) {
    /* Chain edits land here, between blocks, never inside one. */
    apply_commands(e);

    if (frames > e->capacity) {
        /* Should not happen — MaximumFramesPerSlice is pinned to capacity. Stay silent
         * rather than write past the scratch buffers. */
        atomic_fetch_add_explicit(&e->xruns, 1, memory_order_relaxed);
        memset(out_l, 0, (size_t)frames * sizeof(float));
        if (out_r != out_l) memset(out_r, 0, (size_t)frames * sizeof(float));
        return;
    }

    /* FluidSynth mixes into these rather than overwriting them. */
    memset(e->dry_storage, 0, (size_t)e->capacity * e->strips * 2 * sizeof(float));
    if (e->fx_storage) {
        memset(e->fx_storage, 0, (size_t)e->capacity * e->fx_pairs * 2 * sizeof(float));
    }

    if (render_timeline(e, frames) != 0) {
        atomic_fetch_add_explicit(&e->xruns, 1, memory_order_relaxed);
        memset(out_l, 0, (size_t)frames * sizeof(float));
        if (out_r != out_l) memset(out_r, 0, (size_t)frames * sizeof(float));
        return;
    }

    memset(out_l, 0, (size_t)frames * sizeof(float));
    if (out_r != out_l) memset(out_r, 0, (size_t)frames * sizeof(float));

    const int solo = atomic_load_explicit(&e->any_solo, memory_order_relaxed);

    for (int s = 0; s < e->strips; s++) {
        const int muted = atomic_load_explicit(&e->muted[s], memory_order_relaxed);
        const int soloed = atomic_load_explicit(&e->soloed[s], memory_order_relaxed);
        if (solo ? !soloed : muted) {
            atomic_store_explicit(&e->peak[s], 0.0f, memory_order_relaxed);
            if (stems) {
                memset(stems[s * 2], 0, (size_t)frames * sizeof(float));
                memset(stems[s * 2 + 1], 0, (size_t)frames * sizeof(float));
            }
            continue;
        }

        /* Inserts run pre-fader, on the strip's own stereo pair, so the fader controls
         * how much of the processed signal reaches the bus — the mixer convention, and
         * what MixerGraph does. */
        apply_inserts(e, s, e->dry[s * 2], e->dry[s * 2 + 1], frames);

        const float g = atomic_load_explicit(&e->gain[s], memory_order_relaxed);
        const float p = atomic_load_explicit(&e->pan[s], memory_order_relaxed);
        /* Unity at centre, matching MixerGraph: panning attenuates the far side only. */
        const float lg = g * (p > 0.0f ? 1.0f - p : 1.0f);
        const float rg = g * (p < 0.0f ? 1.0f + p : 1.0f);

        const float *sl = e->dry[s * 2];
        const float *sr = e->dry[s * 2 + 1];
        float strip_peak = 0.0f;

        float *stem_l = stems ? stems[s * 2] : NULL;
        float *stem_r = stems ? stems[s * 2 + 1] : NULL;

        for (int i = 0; i < frames; i++) {
            const float l = sl[i] * lg;
            const float r = sr[i] * rg;
            out_l[i] += l;
            out_r[i] += r;
            if (stem_l) {
                stem_l[i] = l;
                stem_r[i] = r;
            }
            const float al = l < 0.0f ? -l : l;
            const float ar = r < 0.0f ? -r : r;
            const float m = al > ar ? al : ar;
            if (m > strip_peak) strip_peak = m;
        }
        atomic_store_explicit(&e->peak[s], strip_peak, memory_order_relaxed);
    }

    /* Reverb and chorus are global send units in FluidSynth, so their return lands on
     * the master bus, not on any strip: a muted strip's tail keeps ringing, exactly as
     * it would through a real send. Even indices are left, odd are right, so the order
     * between units does not matter to the sum. */
    if (fx_l) {
        memset(fx_l, 0, (size_t)frames * sizeof(float));
        memset(fx_r, 0, (size_t)frames * sizeof(float));
    }
    for (int p = 0; p < e->fx_pairs; p++) {
        const float *fl = e->fx[p * 2];
        const float *fr = e->fx[p * 2 + 1];
        for (int i = 0; i < frames; i++) {
            out_l[i] += fl[i];
            out_r[i] += fr[i];
            /* Captured as its own stem, the way a DAW prints a return bus. Without it the
             * stems would be missing the reverb that is audible in the mix, and would sum
             * to something quietly drier than what was exported alongside them. */
            if (fx_l) {
                fx_l[i] += fl[i];
                fx_r[i] += fr[i];
            }
        }
    }

    apply_inserts(e, e->strips, out_l, out_r, frames);

    const float mg = atomic_load_explicit(&e->master_gain, memory_order_relaxed);
    float master_peak = 0.0f;
    for (int i = 0; i < frames; i++) {
        const float l = out_l[i] * mg;
        const float r = out_r[i] * mg;
        out_l[i] = l;
        out_r[i] = r;
        const float al = l < 0.0f ? -l : l;
        const float ar = r < 0.0f ? -r : r;
        const float m = al > ar ? al : ar;
        if (m > master_peak) master_peak = m;
    }
    atomic_store_explicit(&e->master_peak, master_peak, memory_order_relaxed);
}

static OSStatus tonewire_render(void *inRefCon,
                              AudioUnitRenderActionFlags *ioActionFlags,
                              const AudioTimeStamp *inTimeStamp,
                              UInt32 inBusNumber,
                              UInt32 inNumberFrames,
                              AudioBufferList *ioData) {
    (void)ioActionFlags;
    (void)inTimeStamp;
    (void)inBusNumber;

    tonewire_engine *e = (tonewire_engine *)inRefCon;
    float *out_l = (float *)ioData->mBuffers[0].mData;
    float *out_r = ioData->mNumberBuffers > 1 ? (float *)ioData->mBuffers[1].mData : out_l;
    const int frames = (int)inNumberFrames;

    atomic_store_explicit(&e->last_block_frames, frames, memory_order_relaxed);
    render_block(e, out_l, out_r, frames, NULL, NULL, NULL);
    return noErr;
}

/* ------------------------------------------------------------------ */
/* Control API — called from the JVM, never from the render thread.    */
/* ------------------------------------------------------------------ */

void *tonewire_engine_create(void *synth, void *process_fn, void *noteon_fn, void *noteoff_fn,
                           void *cc_fn, void *bend_fn, void *all_notes_off_fn,
                           int strips, int fx_pairs, int capacity, double sample_rate) {
    if (!synth || !process_fn || strips <= 0 || strips > TONEWIRE_MAX_STRIPS || capacity <= 0) {
        return NULL;
    }
    if (fx_pairs > TONEWIRE_MAX_FX_PAIRS) fx_pairs = TONEWIRE_MAX_FX_PAIRS;

    tonewire_engine *e = (tonewire_engine *)calloc(1, sizeof(tonewire_engine));
    if (!e) return NULL;

    e->synth = synth;
    e->process = (fluid_process_fn)process_fn;
    e->noteon = (fluid_noteon_fn)noteon_fn;
    e->noteoff = (fluid_noteoff_fn)noteoff_fn;
    e->cc = (fluid_cc_fn)cc_fn;
    e->pitch_bend = (fluid_bend_fn)bend_fn;
    e->all_notes_off = (fluid_allnotesoff_fn)all_notes_off_fn;
    e->channels = strips;
    /* Everything above the channels is the pool an instrument's extra output buses are
     * drawn from. Sized once, here, because the master insert chain lives at [strips] and
     * an index that moved as buses came and went would take the master with it. */
    e->strips = strips < TONEWIRE_MAX_STRIPS ? TONEWIRE_MAX_STRIPS : strips;
    e->fx_pairs = fx_pairs < 0 ? 0 : fx_pairs;
    e->capacity = capacity;
    e->sample_rate = sample_rate;
    pthread_mutex_init(&e->producer_lock, NULL);

    e->dry_storage = (float *)calloc((size_t)capacity * e->strips * 2, sizeof(float));
    e->dry = (float **)calloc((size_t)e->strips * 2, sizeof(float *));
    if (!e->dry_storage || !e->dry) {
        free(e->dry_storage);
        free(e->dry);
        free(e);
        return NULL;
    }
    for (int i = 0; i < e->strips * 2; i++) e->dry[i] = e->dry_storage + (size_t)i * capacity;

    if (e->fx_pairs > 0) {
        e->fx_storage = (float *)calloc((size_t)capacity * e->fx_pairs * 2, sizeof(float));
        e->fx = (float **)calloc((size_t)e->fx_pairs * 2, sizeof(float *));
        if (!e->fx_storage || !e->fx) {
            free(e->fx_storage);
            free(e->fx);
            free(e->dry_storage);
            free(e->dry);
            free(e);
            return NULL;
        }
        for (int i = 0; i < e->fx_pairs * 2; i++) {
            e->fx[i] = e->fx_storage + (size_t)i * capacity;
        }
    }

    /*
     * Every strip, not just the channels: the pool a multi-output instrument's buses are
     * drawn from needs unity gain too.
     *
     * This loop used to run to the `strips` parameter, which was the whole mixer before
     * the pool existed and is only the channel count now. The pool kept calloc's zero, so
     * a bus rendered into a strip whose fader was all the way down and arrived silent —
     * with the routing, the naming and the stem files all perfectly correct.
     */
    for (int s = 0; s < e->strips; s++) {
        atomic_store(&e->gain[s], 1.0f);
        atomic_store(&e->pan[s], 0.0f);
        atomic_store(&e->muted[s], 0);
        atomic_store(&e->soloed[s], 0);
        atomic_store(&e->peak[s], 0.0f);
    }
    atomic_store(&e->master_gain, 1.0f);
    atomic_store(&e->master_peak, 0.0f);
    atomic_store(&e->any_solo, 0);
    atomic_store(&e->last_block_frames, 0);
    atomic_store(&e->xruns, 0);
    atomic_store(&e->q_head, 0);
    atomic_store(&e->q_tail, 0);
    atomic_store(&e->frames_rendered, 0);
    atomic_store(&e->late_events, 0);
    atomic_store(&e->cmd_head, 0);
    atomic_store(&e->cmd_tail, 0);
    atomic_store(&e->garbage_head, 0);
    atomic_store(&e->garbage_tail, 0);

    return e;
}

/*
 * Queue events, each at an absolute sample position, in non-decreasing time order.
 * Returns how many were accepted; fewer than `count` means the ring is full and the
 * remainder were dropped rather than overwriting queued events.
 *
 * Producer side: locked, because the transport and whoever stops it are not always the
 * same thread. The audio thread never touches this lock.
 */
int tonewire_engine_schedule(void *handle, const int64_t *times, const int32_t *messages, int count) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || !times || !messages || count <= 0) return 0;

    pthread_mutex_lock(&e->producer_lock);
    uint64_t head = atomic_load_explicit(&e->q_head, memory_order_relaxed);
    const uint64_t tail = atomic_load_explicit(&e->q_tail, memory_order_acquire);

    int accepted = 0;
    while (accepted < count && head - tail < TONEWIRE_QUEUE_CAPACITY) {
        const uint64_t slot = head & TONEWIRE_QUEUE_MASK;
        e->q_time[slot] = times[accepted];
        e->q_msg[slot] = messages[accepted];
        head++;
        accepted++;
    }
    /* Release: publishes the slots written above before the consumer can see them. */
    atomic_store_explicit(&e->q_head, head, memory_order_release);
    pthread_mutex_unlock(&e->producer_lock);
    return accepted;
}

/* Drop everything queued. The producer owns head, so moving it to tail empties the ring
 * without either side touching the other's index. */
void tonewire_engine_clear_events(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return;
    pthread_mutex_lock(&e->producer_lock);
    atomic_store_explicit(&e->q_head, atomic_load_explicit(&e->q_tail, memory_order_acquire),
                          memory_order_release);
    pthread_mutex_unlock(&e->producer_lock);
}

/* Destroy everything the audio thread has handed back. Control thread. */
static void drain_garbage(tonewire_engine *e) {
    uint64_t tail = atomic_load_explicit(&e->garbage_tail, memory_order_relaxed);
    const uint64_t head = atomic_load_explicit(&e->garbage_head, memory_order_acquire);
    while (tail != head) {
        tonewire_effect_destroy(e->garbage[tail & TONEWIRE_COMMAND_MASK]);
        tail++;
    }
    atomic_store_explicit(&e->garbage_tail, tail, memory_order_release);
}

/* Queue one command for the audio thread. Returns 0 on success. Control thread. */
static int push_command(tonewire_engine *e, tonewire_command cmd) {
    pthread_mutex_lock(&e->producer_lock);
    const uint64_t head = atomic_load_explicit(&e->cmd_head, memory_order_relaxed);
    const uint64_t tail = atomic_load_explicit(&e->cmd_tail, memory_order_acquire);
    if (head - tail >= TONEWIRE_COMMAND_CAPACITY) {
        pthread_mutex_unlock(&e->producer_lock);
        return -1;
    }
    e->commands[head & TONEWIRE_COMMAND_MASK] = cmd;
    atomic_store_explicit(&e->cmd_head, head + 1, memory_order_release);
    pthread_mutex_unlock(&e->producer_lock);
    return 0;
}

/* Number of insert slots on every strip and on the master bus. */
int tonewire_engine_insert_slots(void) {
    return TONEWIRE_INSERT_SLOTS;
}

/*
 * Render one block with no device, into caller-owned buffers.
 *
 * For exporting stems: the caller drives the clock as fast as it likes rather than waiting
 * out real time, which for a long score is the difference between an export and a coffee
 * break. `stems` takes two pointers per strip and receives each strip's post-fader
 * contribution; `master_l`/`master_r` take the sum. Either may be NULL.
 *
 * The device must be stopped first. This walks the same state the render callback does,
 * and two threads doing that at once would tear a block in half.
 *
 * Returns the frames rendered, or -1 if the engine cannot serve them.
 */
int tonewire_engine_render_offline(void *handle, int frames, float **stems,
                                 float *master_l, float *master_r,
                                 float *fx_l, float *fx_r) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || frames <= 0 || frames > e->capacity) return -1;
    if (e->running) return -1;

    /* The master is not optional even for a caller that only wants stems: a strip is
     * captured on its way into the sum, so the sum has to happen. */
    if (!master_l || !master_r) return -1;

    render_block(e, master_l, master_r, frames, stems, fx_l, fx_r);
    return frames;
}

/*
 * Total mixer strips: one per MIDI channel, plus the pool that a multi-output
 * instrument's extra buses are drawn from. Faders, pans, mutes and meters all address
 * this range.
 */
int tonewire_engine_strip_count(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    return e ? e->strips : 0;
}

/*
 * Where an instrument's output bus renders, or -1 if it has no strip of its own.
 *
 * Bus 0 is always the channel itself. The caller asks rather than computes: which strips
 * a plugin's buses landed on depends on what else was already holding them, and a mixer
 * that guessed would eventually draw someone else's audio under the wrong name.
 */
int tonewire_engine_bus_strip(void *handle, int channel, int bus) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || channel < 0 || channel >= e->channels) return -1;
    if (bus < 0 || bus >= e->bus_count[channel]) return -1;
    return e->bus_strip[channel][bus];
}

/* How many of an instrument's output buses reached the mixer. 0 where there is none. */
int tonewire_engine_bus_count(void *handle, int channel) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || channel < 0 || channel >= e->channels) return 0;
    return e->bus_count[channel];
}

/*
 * Put an effect of `type` in `slot` of `chain`, or clear the slot when type <= 0.
 * `chain` is a strip index, or -1 for the master bus.
 *
 * The effect is built here, on the control thread, where allocating is allowed; the
 * audio thread only swaps a pointer. Whatever was in the slot comes back through the
 * garbage ring and is destroyed on the next call.
 */
/*
 * Where to find the child that hosts plugins out of process, or "" to host them here.
 *
 * Isolation is opt-in rather than the default because it costs a plugin its editor: the
 * window would belong to a process with no user interface. That is a real trade, so it is
 * the user's to make.
 */
static char g_plugin_host[1024];

void tonewire_engine_set_plugin_host(const char *path) {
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
 * up — in a save file, in a log, in a menu.
 */
#define TONEWIRE_VST3_PREFIX "vst3:"

static const char *vst3_id_of(const char *plugin_id) {
    const size_t len = strlen(TONEWIRE_VST3_PREFIX);
    if (strncmp(plugin_id, TONEWIRE_VST3_PREFIX, len) == 0) return plugin_id + len;
    return NULL;
}

/* Build a plugin the way the user asked for it: in its own process, or in this one. */
static tonewire_effect *create_plugin(const char *plugin_id, int as_instrument,
                                    double sample_rate, uint32_t max_frames) {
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

/* Hand a prepared effect (or NULL to clear) to the audio thread. Takes ownership. */
static int place_insert(tonewire_engine *e, int chain, int slot, tonewire_effect *effect) {
    const int index = chain < 0 ? e->strips : chain;
    if (index < 0 || index > e->strips || slot < 0 || slot >= TONEWIRE_INSERT_SLOTS) {
        tonewire_effect_destroy(effect);
        return -1;
    }

    tonewire_command cmd = {TONEWIRE_CMD_SET_INSERT, index, slot, 0, 0.0f, effect};
    if (push_command(e, cmd) != 0) {
        tonewire_effect_destroy(effect);
        return -1;
    }
    return 0;
}

int tonewire_engine_set_insert(void *handle, int chain, int slot, int type) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return -1;

    drain_garbage(e);

    tonewire_effect *effect = NULL;
    if (type > 0) {
        effect = tonewire_effect_create(type, e->sample_rate);
        if (!effect) return -1;
    }
    return place_insert(e, chain, slot, effect);
}

/*
 * Put a hosted CLAP plugin in a slot. It arrives as an ordinary tonewire_effect, so from
 * here on the mixer treats it exactly like the built-in reverb.
 *
 * Instantiating happens here, on the control thread, because loading a shared library
 * and letting a plugin allocate is emphatically not audio-thread work.
 */
int tonewire_engine_set_insert_plugin(void *handle, int chain, int slot, const char *plugin_id) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || !plugin_id) return -1;

    drain_garbage(e);

    tonewire_effect *effect = create_plugin(plugin_id, 0, e->sample_rate, (uint32_t)e->capacity);
    if (!effect) return -1;
    return place_insert(e, chain, slot, effect);
}

int tonewire_engine_set_insert_param(void *handle, int chain, int slot, int param, float value) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return -1;

    const int index = chain < 0 ? e->strips : chain;
    if (index < 0 || index > e->strips || slot < 0 || slot >= TONEWIRE_INSERT_SLOTS) return -1;

    tonewire_command cmd = {TONEWIRE_CMD_SET_PARAM, index, slot, param, value, NULL};
    return push_command(e, cmd);
}

/*
 * Give strip `chain` an instrument plugin, or clear it with a NULL id. Returns 0 on
 * success. From then on that MIDI channel's notes go to the plugin and its audio becomes
 * the channel's stem — the synth is left with nothing to play for it.
 */
int tonewire_engine_set_instrument(void *handle, int chain, const char *plugin_id) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || chain < 0 || chain >= e->channels) return -1;

    drain_garbage(e);

    tonewire_effect *effect = NULL;
    if (plugin_id && plugin_id[0]) {
        effect = create_plugin(plugin_id, 1, e->sample_rate, (uint32_t)e->capacity);
        if (!effect) return -1;
        /* A bridged plugin was already checked when it was chosen from the menu; asking
         * again would mean a round trip for a question the descriptor answered. */
        const int takes_notes = effect->type == TONEWIRE_EFFECT_VST3
                                    ? tonewire_vst3_accepts_notes(effect)
                                    : (effect->type != TONEWIRE_EFFECT_CLAP ||
                                       tonewire_clap_accepts_notes(effect));
        if (!takes_notes) {
            /* An effect plugin in an instrument slot would sit there silently forever. */
            tonewire_effect_destroy(effect);
            return -1;
        }
    }

    tonewire_command cmd = {TONEWIRE_CMD_SET_INSTRUMENT, chain, 0, 0, 0.0f, effect};
    if (push_command(e, cmd) != 0) {
        tonewire_effect_destroy(effect);
        return -1;
    }
    return 0;
}

/*
 * Release every note held by instruments — one channel, or all of them with chain < 0.
 *
 * The synth has its own reset and hears nothing about this; a plugin standing in for a
 * channel would otherwise keep sounding after the transport stopped, because stopping
 * has never been anything the audio path had to tell it about.
 */
int tonewire_engine_all_notes_off(void *handle, int chain) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return -1;

    tonewire_command cmd = {TONEWIRE_CMD_ALL_NOTES_OFF, chain, 0, 0, 0.0f, NULL};
    return push_command(e, cmd);
}

/* The instrument on a strip, for control-side calls such as opening its editor. */
void *tonewire_engine_instrument(void *handle, int chain) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || chain < 0 || chain >= e->channels) return NULL;
    return e->instruments[chain];
}

/*
 * Editors, for whichever kind of plugin is in hand.
 *
 * The dispatch lives here rather than in Kotlin because this is where the effect types
 * are known. Everything above sees one question — does this thing have an editor, and
 * please open it — which is all it should have to know.
 */
int tonewire_engine_editor_available(void *effect) {
    tonewire_effect *fx = (tonewire_effect *)effect;
    if (!fx) return 0;
    if (fx->type == TONEWIRE_EFFECT_VST3) return tonewire_vst3_gui_available(fx);
    if (fx->type == TONEWIRE_EFFECT_CLAP) return tonewire_clap_gui_available(fx);
    if (fx->type == TONEWIRE_EFFECT_BRIDGE) return tonewire_bridge_editor_available(fx);
    return 0;
}

int tonewire_engine_editor_open(void *effect, const char *title) {
    tonewire_effect *fx = (tonewire_effect *)effect;
    if (!fx) return -1;
    if (fx->type == TONEWIRE_EFFECT_VST3) return tonewire_vst3_gui_open(fx, title);
    if (fx->type == TONEWIRE_EFFECT_CLAP) return tonewire_clap_gui_open(fx, title);
    if (fx->type == TONEWIRE_EFFECT_BRIDGE) return tonewire_bridge_editor_open(fx, title);
    return -1;
}

void tonewire_engine_editor_close(void *effect) {
    tonewire_effect *fx = (tonewire_effect *)effect;
    if (!fx) return;
    if (fx->type == TONEWIRE_EFFECT_VST3) tonewire_vst3_gui_close(fx);
    else if (fx->type == TONEWIRE_EFFECT_CLAP) tonewire_clap_gui_close(fx);
    else if (fx->type == TONEWIRE_EFFECT_BRIDGE) tonewire_bridge_editor_close(fx);
}

/*
 * The effect currently in a slot, for control-side calls that must reach it directly —
 * opening a plugin's editor, chiefly.
 *
 * The audio thread owns these pointers, so this is a deliberate narrow exception: the
 * value is only ever used from the main thread for GUI work, and a slot cannot change
 * underneath it because chain edits are issued from that same thread.
 */
void *tonewire_engine_insert_effect(void *handle, int chain, int slot) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return NULL;
    const int index = chain < 0 ? e->strips : chain;
    if (index < 0 || index > e->strips || slot < 0 || slot >= TONEWIRE_INSERT_SLOTS) return NULL;
    return e->inserts[index][slot];
}

/* Frames rendered since the engine started — the clock events are scheduled against. */
int64_t tonewire_engine_sample_position(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return 0;
    return atomic_load_explicit(&e->frames_rendered, memory_order_relaxed);
}

/* Events applied later than their sample because the producer stalled. */
int64_t tonewire_engine_late_events(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return 0;
    return atomic_load_explicit(&e->late_events, memory_order_relaxed);
}

int tonewire_engine_start(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || e->running) return e ? 0 : -1;

    AudioComponentDescription desc = {0};
    desc.componentType = kAudioUnitType_Output;
    /* DefaultOutput follows the user's output device and converts sample rate for us, so
     * the synth can stay at its own rate regardless of what the hardware runs at. */
    desc.componentSubType = kAudioUnitSubType_DefaultOutput;
    desc.componentManufacturer = kAudioUnitManufacturer_Apple;

    AudioComponent comp = AudioComponentFindNext(NULL, &desc);
    if (!comp) return -1;
    if (AudioComponentInstanceNew(comp, &e->unit) != noErr) return -1;

    AudioStreamBasicDescription fmt = {0};
    fmt.mSampleRate = e->sample_rate;
    fmt.mFormatID = kAudioFormatLinearPCM;
    /* Non-interleaved float: mBuffers[0] is left, [1] is right, which is exactly the
     * planar layout the mixer already works in. */
    fmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked |
                       kAudioFormatFlagIsNonInterleaved;
    fmt.mFramesPerPacket = 1;
    fmt.mChannelsPerFrame = 2;
    fmt.mBitsPerChannel = 32;
    fmt.mBytesPerFrame = sizeof(float);
    fmt.mBytesPerPacket = sizeof(float);

    if (AudioUnitSetProperty(e->unit, kAudioUnitProperty_StreamFormat,
                             kAudioUnitScope_Input, 0, &fmt, sizeof(fmt)) != noErr) {
        AudioComponentInstanceDispose(e->unit);
        e->unit = NULL;
        return -1;
    }

    UInt32 max_frames = (UInt32)e->capacity;
    AudioUnitSetProperty(e->unit, kAudioUnitProperty_MaximumFramesPerSlice,
                         kAudioUnitScope_Global, 0, &max_frames, sizeof(max_frames));

    AURenderCallbackStruct cb = {0};
    cb.inputProc = tonewire_render;
    cb.inputProcRefCon = e;
    if (AudioUnitSetProperty(e->unit, kAudioUnitProperty_SetRenderCallback,
                             kAudioUnitScope_Input, 0, &cb, sizeof(cb)) != noErr) {
        AudioComponentInstanceDispose(e->unit);
        e->unit = NULL;
        return -1;
    }

    if (AudioUnitInitialize(e->unit) != noErr) {
        AudioComponentInstanceDispose(e->unit);
        e->unit = NULL;
        return -1;
    }
    if (AudioOutputUnitStart(e->unit) != noErr) {
        AudioUnitUninitialize(e->unit);
        AudioComponentInstanceDispose(e->unit);
        e->unit = NULL;
        return -1;
    }

    e->running = 1;
    return 0;
}

void tonewire_engine_stop(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || !e->running) return;
    AudioOutputUnitStop(e->unit);
    AudioUnitUninitialize(e->unit);
    AudioComponentInstanceDispose(e->unit);
    e->unit = NULL;
    e->running = 0;
}

void tonewire_engine_destroy(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return;
    tonewire_engine_stop(e);
    /* The device is stopped, so the audio thread is gone and these are ours to free. */
    drain_garbage(e);
    for (int chain = 0; chain <= e->strips && chain <= TONEWIRE_MAX_STRIPS; chain++) {
        for (int slot = 0; slot < TONEWIRE_INSERT_SLOTS; slot++) {
            tonewire_effect_destroy(e->inserts[chain][slot]);
            e->inserts[chain][slot] = NULL;
        }
    }
    for (int s = 0; s < e->strips && s < TONEWIRE_MAX_STRIPS; s++) {
        tonewire_effect_destroy(e->instruments[s]);
        e->instruments[s] = NULL;
    }
    pthread_mutex_destroy(&e->producer_lock);
    free(e->fx);
    free(e->fx_storage);
    free(e->dry);
    free(e->dry_storage);
    free(e);
}

void tonewire_engine_set_gain(void *handle, int strip, float value) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || strip < 0 || strip >= e->strips) return;
    atomic_store_explicit(&e->gain[strip], value, memory_order_relaxed);
}

void tonewire_engine_set_pan(void *handle, int strip, float value) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || strip < 0 || strip >= e->strips) return;
    atomic_store_explicit(&e->pan[strip], clampf(value, -1.0f, 1.0f), memory_order_relaxed);
}

void tonewire_engine_set_muted(void *handle, int strip, int value) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || strip < 0 || strip >= e->strips) return;
    atomic_store_explicit(&e->muted[strip], value ? 1 : 0, memory_order_relaxed);
}

void tonewire_engine_set_soloed(void *handle, int strip, int value) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || strip < 0 || strip >= e->strips) return;
    atomic_store_explicit(&e->soloed[strip], value ? 1 : 0, memory_order_relaxed);

    int any = 0;
    for (int s = 0; s < e->strips; s++) {
        if (atomic_load_explicit(&e->soloed[s], memory_order_relaxed)) {
            any = 1;
            break;
        }
    }
    atomic_store_explicit(&e->any_solo, any, memory_order_relaxed);
}

void tonewire_engine_set_master_gain(void *handle, float value) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return;
    atomic_store_explicit(&e->master_gain, value, memory_order_relaxed);
}

float tonewire_engine_get_master_gain(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return 1.0f;
    return atomic_load_explicit(&e->master_gain, memory_order_relaxed);
}

float tonewire_engine_peak(void *handle, int strip) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e || strip < 0 || strip >= e->strips) return 0.0f;
    return atomic_load_explicit(&e->peak[strip], memory_order_relaxed);
}

float tonewire_engine_master_peak(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return 0.0f;
    return atomic_load_explicit(&e->master_peak, memory_order_relaxed);
}

void tonewire_engine_clear_meters(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return;
    for (int s = 0; s < e->strips; s++) {
        atomic_store_explicit(&e->peak[s], 0.0f, memory_order_relaxed);
    }
    atomic_store_explicit(&e->master_peak, 0.0f, memory_order_relaxed);
}

/* Round-trip latency estimate: the device hands us blocks of this size and is at least
 * double-buffered, so two blocks is the honest floor. Zero until the first callback. */
double tonewire_engine_latency_ms(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return 0.0;
    const int frames = atomic_load_explicit(&e->last_block_frames, memory_order_relaxed);
    if (frames <= 0 || e->sample_rate <= 0.0) return 0.0;
    return (double)frames * 2.0 * 1000.0 / e->sample_rate;
}

int tonewire_engine_xruns(void *handle) {
    tonewire_engine *e = (tonewire_engine *)handle;
    if (!e) return 0;
    return atomic_load_explicit(&e->xruns, memory_order_relaxed);
}
