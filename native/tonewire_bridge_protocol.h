// SPDX-License-Identifier: MIT
/*
 * The contract between the engine and a plugin host child process.
 *
 * One shared-memory block per hosted plugin, and nothing else: audio never travels down a
 * pipe. The parent writes a block of input, hands over, and reads the output back out of
 * the same memory.
 *
 * ## Why a child process at all
 * In-process, a plugin that crashes takes the editor and the unsaved score with it. Third-
 * party code in the audio path is exactly the code least worth trusting with that. Across
 * a process boundary the worst case becomes one silent channel and a message.
 *
 * ## Handshake
 * The parent bumps `request` and wakes the child through a semaphore; the child renders
 * and bumps `reply`. The parent then waits on `reply` with a **deadline**, and that
 * deadline is the whole point: a child that has crashed, hung or been stopped in a
 * debugger simply never answers, and a real-time thread cannot wait to find out. On
 * expiry the parent gives up on that plugin for good and outputs silence.
 *
 * Note the asymmetry: the child sleeps on a semaphore because it can afford to, while the
 * parent spins on an atomic because it cannot afford a syscall that might not return.
 * macOS has no `sem_timedwait`, so a bounded wait has to be built rather than asked for.
 *
 * ## Versioning
 * `protocol_version` is checked on both sides at startup and the child refuses a mismatch.
 * The parent ships its own child binary, so they normally agree — but a stale one left in
 * a temporary directory must fail loudly rather than misread the layout.
 */
#ifndef TONEWIRE_BRIDGE_PROTOCOL_H
#define TONEWIRE_BRIDGE_PROTOCOL_H

#include <stdatomic.h>
#include <stdint.h>

#define TONEWIRE_BRIDGE_PROTOCOL_VERSION 2

/* Matches the engine's largest block; the shared block is sized for the worst case so a
 * render never has to allocate or renegotiate. */
#define TONEWIRE_BRIDGE_MAX_FRAMES 4096
#define TONEWIRE_BRIDGE_MAX_EVENTS 256

enum {
    TONEWIRE_BRIDGE_CMD_PROCESS = 0,
    TONEWIRE_BRIDGE_CMD_QUIT = 1
};

#define TONEWIRE_BRIDGE_TITLE_LEN 128

enum {
    /* Packed exactly like ScheduledMidi: type(8) | channel(8) | data1(8) | data2(8). */
    TONEWIRE_BRIDGE_EVENT_MIDI = 0,
    /* A plugin parameter: `param` carries the id, `value` the setting. */
    TONEWIRE_BRIDGE_EVENT_PARAM = 1
};

typedef struct {
    int32_t kind;
    int32_t message; /* packed MIDI, for TONEWIRE_BRIDGE_EVENT_MIDI */
    uint32_t param;
    float value;
} tonewire_bridge_event;

typedef struct {
    /* Fixed at startup, read by both sides before anything else. */
    uint32_t protocol_version;
    uint32_t max_frames;
    double sample_rate;
    int32_t is_instrument;
    int32_t reserved;

    /* Handshake counters. The parent owns `request`, the child owns `reply`, and a block
     * has been rendered when they match. */
    _Atomic uint64_t request;
    _Atomic uint64_t reply;

    /* Set by the child once it has a plugin running, so the parent knows whether the
     * thing it spawned is worth talking to. */
    _Atomic int32_t ready;
    _Atomic int32_t failed;

    /*
     * The editor, which lives entirely in the child.
     *
     * It has to: a plugin's window belongs to the process that created it, and moving one
     * across a process boundary is not something AppKit offers. So the child runs a real
     * run loop and shows the window itself, and the parent only says whether it wants one
     * open. `editor_seq` changes when `editor_wanted` does, because the child sleeps and
     * needs an edge to notice rather than a level to poll.
     */
    _Atomic int32_t editor_available;
    _Atomic int32_t editor_open;
    _Atomic int32_t editor_wanted;
    _Atomic uint64_t editor_seq;
    char editor_title[TONEWIRE_BRIDGE_TITLE_LEN];

    /* Per-block payload. */
    int32_t command;
    int32_t frames;
    int32_t event_count;
    int32_t reserved2;
    tonewire_bridge_event events[TONEWIRE_BRIDGE_MAX_EVENTS];

    /* Planar stereo, in place: the parent writes input here and reads output from the
     * same buffers, as an insert would. */
    float left[TONEWIRE_BRIDGE_MAX_FRAMES];
    float right[TONEWIRE_BRIDGE_MAX_FRAMES];
} tonewire_bridge_shared;

#endif /* TONEWIRE_BRIDGE_PROTOCOL_H */
