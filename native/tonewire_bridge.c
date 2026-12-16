// SPDX-License-Identifier: MIT
/*
 * Hosting a plugin in a child process, from this side. See tonewire_bridge_protocol.h for
 * the contract and the reasoning.
 *
 * The result is a `tonewire_effect` like any other, which is the point: isolation is a
 * transport detail, not a second kind of insert. The mixer, the instrument slot and the
 * persistence layer are all unchanged by it.
 */

#include "tonewire_bridge.h"
#include "tonewire_bridge_protocol.h"

#include <errno.h>
#include <sched.h>
#include <fcntl.h>
#include <semaphore.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

/*
 * How long a block waits for the child before giving up on *that block*.
 *
 * Short, because this is spent spinning on the audio thread: waiting longer than a block
 * period does not rescue the block, it only delays the next one. A render normally takes
 * microseconds, so five milliseconds is already a large multiple of the expected case.
 */
#define TONEWIRE_BRIDGE_DEADLINE_NS (5 * 1000 * 1000L)

/*
 * How many blocks in a row may be missed before the plugin is written off.
 *
 * A missed deadline is not evidence of a crash. General-purpose operating systems
 * deschedule threads; a plugin drawing its editor competes for the same CPU; a machine
 * under load makes both worse. An earlier version treated the first miss as fatal, and
 * the result was exactly what that predicts — a healthy plugin working for a while and
 * then falling permanently silent.
 *
 * A dead *process* is different, and is detected directly rather than inferred. This
 * threshold only catches the remaining case: a child alive but wedged.
 */
#define TONEWIRE_BRIDGE_MAX_CONSECUTIVE_MISSES 400

/* How long to wait, at startup, for the child to report a loaded plugin. */
#define TONEWIRE_BRIDGE_STARTUP_MS 5000

typedef struct {
    tonewire_bridge_shared *shared;
    sem_t *wake;
    pid_t child;
    char shm_name[64];
    char sem_name[64];

    uint64_t sequence;
    /* Written on the audio thread, read from the interface thread to draw the strip —
     * hence atomic, like every other counter that crosses that line. */
    _Atomic int dead;               /* the child is gone for good; stay quiet from here on */
    _Atomic uint64_t total_misses;  /* every block the child was late for, ever */
    int reported;  /* say so once, not once per block */
    int misses;    /* consecutive blocks the child did not answer in time */
} bridge_state;

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* Wait for the child to answer `sequence`, or give up. 0 on success. */
static int await_reply(bridge_state *state, uint64_t sequence) {
    const uint64_t deadline = now_ns() + TONEWIRE_BRIDGE_DEADLINE_NS;
    for (;;) {
        if (atomic_load_explicit(&state->shared->reply, memory_order_acquire) >= sequence) return 0;
        if (now_ns() > deadline) return -1;
        /* Spin rather than sleep: the answer is normally microseconds away, and this
         * thread has a block to deliver. Yielding keeps it from starving the child on a
         * busy machine. */
        sched_yield();
    }
}

static void bridge_fail(bridge_state *state, const char *why) {
    atomic_store_explicit(&state->dead, 1, memory_order_relaxed);
    if (!state->reported) {
        state->reported = 1;
        fprintf(stderr, "[bridge] plugin process %s — channel muted, the app is fine\n", why);
    }
}

/* Has the child actually exited? This is the difference between crashed and merely late,
 * and it is answerable rather than guessable. */
static int child_has_exited(bridge_state *state) {
    if (state->child <= 0) return 1;
    int status = 0;
    const pid_t result = waitpid(state->child, &status, WNOHANG);
    if (result == state->child) {
        state->child = 0;
        return 1;
    }
    return result < 0; /* no such process */
}

static void bridge_process(void *opaque, float *left, float *right, int frames) {
    bridge_state *state = (bridge_state *)opaque;
    if (atomic_load_explicit(&state->dead, memory_order_relaxed) ||
        frames <= 0 || frames > TONEWIRE_BRIDGE_MAX_FRAMES) {
        memset(left, 0, (size_t)frames * sizeof(float));
        memset(right, 0, (size_t)frames * sizeof(float));
        return;
    }

    tonewire_bridge_shared *shared = state->shared;
    memcpy(shared->left, left, (size_t)frames * sizeof(float));
    memcpy(shared->right, right, (size_t)frames * sizeof(float));
    shared->frames = frames;
    shared->command = TONEWIRE_BRIDGE_CMD_PROCESS;

    const uint64_t sequence = ++state->sequence;
    atomic_store_explicit(&shared->request, sequence, memory_order_release);
    sem_post(state->wake);

    if (await_reply(state, sequence) != 0) {
        /* Late, not necessarily gone. Drop this block and let the next one try. */
        state->misses++;
        atomic_fetch_add_explicit(&state->total_misses, 1, memory_order_relaxed);

        if (child_has_exited(state)) {
            bridge_fail(state, "exited");
        } else if (state->misses >= TONEWIRE_BRIDGE_MAX_CONSECUTIVE_MISSES) {
            bridge_fail(state, "stopped responding");
        }

        memset(left, 0, (size_t)frames * sizeof(float));
        memset(right, 0, (size_t)frames * sizeof(float));
        return;
    }

    state->misses = 0;
    memcpy(left, shared->left, (size_t)frames * sizeof(float));
    memcpy(right, shared->right, (size_t)frames * sizeof(float));
    shared->event_count = 0;
}

/* Queue an event for the next block. Same rules as the in-process queue: audio thread. */
static void bridge_queue(bridge_state *state, tonewire_bridge_event event) {
    if (state->dead) return;
    tonewire_bridge_shared *shared = state->shared;
    if (shared->event_count >= TONEWIRE_BRIDGE_MAX_EVENTS) return;
    shared->events[shared->event_count++] = event;
}

void tonewire_bridge_queue_midi(tonewire_effect *effect, int32_t message) {
    if (!effect || effect->type != TONEWIRE_EFFECT_BRIDGE) return;
    tonewire_bridge_event event = {TONEWIRE_BRIDGE_EVENT_MIDI, message, 0, 0.0f};
    bridge_queue((bridge_state *)effect->state, event);
}

static void bridge_set_param(void *opaque, int index, float value) {
    tonewire_bridge_event event = {TONEWIRE_BRIDGE_EVENT_PARAM, 0, (uint32_t)index, value};
    bridge_queue((bridge_state *)opaque, event);
}

static void bridge_reset(void *opaque) {
    bridge_state *state = (bridge_state *)opaque;
    if (!state->dead) state->shared->event_count = 0;
}

static void bridge_destroy(void *opaque) {
    bridge_state *state = (bridge_state *)opaque;
    if (!state) return;

    if (!state->dead && state->shared) {
        state->shared->command = TONEWIRE_BRIDGE_CMD_QUIT;
        atomic_store_explicit(&state->shared->request, ++state->sequence, memory_order_release);
        sem_post(state->wake);
    }

    if (state->child > 0) {
        /* Give it a moment to leave politely, then insist. A plugin that will not exit
         * must not keep the application from doing so. */
        for (int i = 0; i < 50; i++) {
            int status = 0;
            if (waitpid(state->child, &status, WNOHANG) == state->child) {
                state->child = 0;
                break;
            }
            usleep(2000);
        }
        if (state->child > 0) {
            kill(state->child, SIGKILL);
            waitpid(state->child, NULL, 0);
        }
    }

    if (state->wake) sem_close(state->wake);
    if (state->sem_name[0]) sem_unlink(state->sem_name);
    if (state->shared) munmap(state->shared, sizeof(tonewire_bridge_shared));
    if (state->shm_name[0]) shm_unlink(state->shm_name);
    free(state);
}

/*
 * The editor lives in the child, so these only carry the wish across.
 *
 * Deliberately not synchronous: this is called from the interface thread, and waiting on
 * a plugin to build its window — which can take a moment — would freeze the very
 * interface the user just clicked in. The child reports back through `editor_open`.
 */
int tonewire_bridge_editor_available(tonewire_effect *effect) {
    if (!effect || effect->type != TONEWIRE_EFFECT_BRIDGE) return 0;
    bridge_state *state = (bridge_state *)effect->state;
    if (state->dead) return 0;
    return atomic_load_explicit(&state->shared->editor_available, memory_order_acquire);
}

static int bridge_editor_set(tonewire_effect *effect, int wanted, const char *title) {
    if (!effect || effect->type != TONEWIRE_EFFECT_BRIDGE) return -1;
    bridge_state *state = (bridge_state *)effect->state;
    if (state->dead) return -1;

    if (title) {
        strncpy(state->shared->editor_title, title, TONEWIRE_BRIDGE_TITLE_LEN - 1);
        state->shared->editor_title[TONEWIRE_BRIDGE_TITLE_LEN - 1] = '\0';
    }
    atomic_store_explicit(&state->shared->editor_wanted, wanted, memory_order_release);
    atomic_fetch_add_explicit(&state->shared->editor_seq, 1, memory_order_release);
    sem_post(state->wake);
    return 0;
}

int tonewire_bridge_editor_open(tonewire_effect *effect, const char *title) {
    return bridge_editor_set(effect, 1, title);
}

void tonewire_bridge_editor_close(tonewire_effect *effect) {
    bridge_editor_set(effect, 0, NULL);
}

/* Blocks the child failed to deliver on time. Non-zero is worth knowing about even when
 * the plugin recovered: it means the machine, or the plugin, is close to the edge. */
int64_t tonewire_bridge_late_blocks(tonewire_effect *effect) {
    if (!effect || effect->type != TONEWIRE_EFFECT_BRIDGE) return 0;
    return (int64_t)atomic_load_explicit(
        &((bridge_state *)effect->state)->total_misses, memory_order_relaxed);
}

int tonewire_bridge_is_isolated(tonewire_effect *effect) {
    return effect && effect->type == TONEWIRE_EFFECT_BRIDGE ? 1 : 0;
}

int tonewire_bridge_child_pid(tonewire_effect *effect) {
    if (!effect || effect->type != TONEWIRE_EFFECT_BRIDGE) return 0;
    return (int)((bridge_state *)effect->state)->child;
}

int tonewire_bridge_is_alive(tonewire_effect *effect) {
    if (!effect || effect->type != TONEWIRE_EFFECT_BRIDGE) return 0;
    return atomic_load_explicit(&((bridge_state *)effect->state)->dead, memory_order_relaxed)
        ? 0 : 1;
}

tonewire_effect *tonewire_bridge_create(const char *host_binary,
                                    const char *search_path,
                                    const char *plugin_id,
                                    int as_instrument,
                                    double sample_rate,
                                    uint32_t max_frames) {
    if (!host_binary || !plugin_id || max_frames == 0 || max_frames > TONEWIRE_BRIDGE_MAX_FRAMES) {
        return NULL;
    }

    bridge_state *state = (bridge_state *)calloc(1, sizeof(bridge_state));
    if (!state) return NULL;

    /* Names are per-instance: two plugins, or two apps using the engine, must not collide. */
    static _Atomic uint32_t counter = 0;
    const uint32_t serial = atomic_fetch_add(&counter, 1);
    snprintf(state->shm_name, sizeof(state->shm_name), "/tonewire-%d-%u", (int)getpid(), serial);
    snprintf(state->sem_name, sizeof(state->sem_name), "/tonewire-s-%d-%u", (int)getpid(), serial);

    shm_unlink(state->shm_name); /* in case a previous run died without cleaning up */
    const int fd = shm_open(state->shm_name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) {
        free(state);
        return NULL;
    }
    if (ftruncate(fd, sizeof(tonewire_bridge_shared)) != 0) {
        close(fd);
        shm_unlink(state->shm_name);
        free(state);
        return NULL;
    }

    state->shared = (tonewire_bridge_shared *)mmap(NULL, sizeof(tonewire_bridge_shared),
                                                 PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (state->shared == MAP_FAILED) {
        state->shared = NULL;
        shm_unlink(state->shm_name);
        free(state);
        return NULL;
    }

    memset(state->shared, 0, sizeof(tonewire_bridge_shared));
    state->shared->protocol_version = TONEWIRE_BRIDGE_PROTOCOL_VERSION;
    state->shared->max_frames = max_frames;
    state->shared->sample_rate = sample_rate;
    state->shared->is_instrument = as_instrument;

    sem_unlink(state->sem_name);
    state->wake = sem_open(state->sem_name, O_CREAT | O_EXCL, 0600, 0);
    if (state->wake == SEM_FAILED) {
        state->wake = NULL;
        bridge_destroy(state);
        return NULL;
    }

    char instrument_arg[2] = {as_instrument ? '1' : '0', '\0'};
    char *argv[] = {(char *)host_binary,      state->shm_name, state->sem_name,
                    (char *)(search_path ? search_path : ""), (char *)plugin_id,
                    instrument_arg,           NULL};

    if (posix_spawn(&state->child, host_binary, NULL, NULL, argv, environ) != 0) {
        fprintf(stderr, "[bridge] could not start %s: %s\n", host_binary, strerror(errno));
        state->child = 0;
        bridge_destroy(state);
        return NULL;
    }

    /* Wait for it to report a loaded plugin. Loading can be slow — a sampler may read
     * hundreds of megabytes — so this is patient, and it happens off the audio thread. */
    const uint64_t deadline = now_ns() + (uint64_t)TONEWIRE_BRIDGE_STARTUP_MS * 1000000ULL;
    while (!atomic_load_explicit(&state->shared->ready, memory_order_acquire)) {
        if (atomic_load_explicit(&state->shared->failed, memory_order_acquire) ||
            now_ns() > deadline) {
            fprintf(stderr, "[bridge] %s did not start in its own process\n", plugin_id);
            bridge_destroy(state);
            return NULL;
        }
        usleep(2000);
    }

    tonewire_effect *effect = (tonewire_effect *)calloc(1, sizeof(tonewire_effect));
    if (!effect) {
        bridge_destroy(state);
        return NULL;
    }
    effect->state = state;
    effect->type = TONEWIRE_EFFECT_BRIDGE;
    effect->process = bridge_process;
    effect->set_param = bridge_set_param;
    effect->reset = bridge_reset;
    effect->destroy = bridge_destroy;
    return effect;
}
