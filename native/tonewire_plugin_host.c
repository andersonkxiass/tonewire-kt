// SPDX-License-Identifier: MIT
/*
 * tonewire-plugin-host — a plugin, in its own process.
 *
 * Started by the parent with everything it needs on the command line, this attaches to a
 * shared block, loads one plugin, and renders whatever it is handed until told to stop.
 * If it dies, that is the entire loss: the parent notices, mutes the channel and carries
 * on with the score intact.
 *
 * ## Why the main thread does nothing obvious
 * The plugin's editor is a window, and a window belongs to the process that made it —
 * there is no handing one across a process boundary. So this process shows the editor
 * itself, which means it needs a real AppKit run loop on its first thread. Rendering
 * therefore happens on a worker, and `main` becomes the run loop. That is the opposite of
 * where the interesting work usually goes, and the reason is entirely about who owns
 * windows.
 *
 * Deliberately small otherwise. Every line here runs where a crash is survivable, so
 * there is nothing to gain by putting more of the application in it.
 *
 * Usage: tonewire-plugin-host <shm-name> <sem-name> <search-path> <plugin-id> <instrument?>
 */

#include "tonewire_bridge_protocol.h"
#include "tonewire_clap.h"
#include "tonewire_effects.h"
#include "tonewire_platform_window.h"
#include "tonewire_vst3.h"

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static tonewire_bridge_shared *g_shared;
static sem_t *g_wake;
static tonewire_effect *g_effect;
static uint64_t g_editor_seen;

/* Open or close the editor to match what the parent asked for. Main thread. */
static void apply_editor_request(void *unused) {
    (void)unused;
    const int wanted = atomic_load_explicit(&g_shared->editor_wanted, memory_order_acquire);
    const int open = atomic_load_explicit(&g_shared->editor_open, memory_order_relaxed);
    if (wanted == open) return;

    if (wanted) {
        int ok;
        if (g_effect->type == TONEWIRE_EFFECT_VST3) {
            ok = tonewire_vst3_gui_open(g_effect, g_shared->editor_title) == 0;
        } else {
            ok = tonewire_clap_gui_open(g_effect, g_shared->editor_title) == 0;
        }
        atomic_store_explicit(&g_shared->editor_open, ok ? 1 : 0, memory_order_release);
    } else {
        if (g_effect->type == TONEWIRE_EFFECT_VST3) tonewire_vst3_gui_close(g_effect);
        else tonewire_clap_gui_close(g_effect);
        atomic_store_explicit(&g_shared->editor_open, 0, memory_order_release);
    }
}

/* The render loop. Everything here is audio work; nothing here touches a window. */
static void *render_loop(void *unused) {
    (void)unused;

    /*
     * This thread owes the parent an answer inside an audio block, so it has to be
     * scheduled like audio work rather than like a background task. Without this it is an
     * ordinary thread competing with everything else on the machine — including the
     * plugin's own editor, drawing on the main thread of this very process — and the
     * parent sees a plugin that works until something else wants the CPU.
     */
    struct sched_param param;
    memset(&param, 0, sizeof(param));
    param.sched_priority = sched_get_priority_max(SCHED_FIFO);
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &param) != 0) {
        /* Not fatal: it merely means being late is likelier, which the parent tolerates. */
        fprintf(stderr, "tonewire-plugin-host: could not raise render thread priority\n");
    }

    for (;;) {
        while (sem_wait(g_wake) != 0) {
            /* interrupted by a signal — try again */
        }

        const uint64_t editor_seq = atomic_load_explicit(&g_shared->editor_seq, memory_order_acquire);
        if (editor_seq != g_editor_seen) {
            g_editor_seen = editor_seq;
            /* Handed over, not waited on. Building a plugin's window can take far longer
             * than an audio block, and this thread owes the parent an answer within one —
             * waiting here would have the plugin declared crashed while it was busy
             * opening its own editor. */
            tonewire_dispatch_on_main(apply_editor_request, NULL);
        }

        const uint64_t request = atomic_load_explicit(&g_shared->request, memory_order_acquire);
        if (request == atomic_load_explicit(&g_shared->reply, memory_order_relaxed)) continue;

        if (g_shared->command == TONEWIRE_BRIDGE_CMD_QUIT) {
            atomic_store_explicit(&g_shared->reply, request, memory_order_release);
            break;
        }

        const int frames = g_shared->frames;
        if (frames > 0 && frames <= (int)g_shared->max_frames) {
            const int count = g_shared->event_count;
            for (int i = 0; i < count && i < TONEWIRE_BRIDGE_MAX_EVENTS; i++) {
                const tonewire_bridge_event *event = &g_shared->events[i];
                if (event->kind == TONEWIRE_BRIDGE_EVENT_PARAM) {
                    tonewire_effect_set_param(g_effect, (int)event->param, event->value);
                    continue;
                }

                const int32_t message = event->message;
                const int type = (message >> 24) & 0xFF;
                const int chan = (message >> 16) & 0xFF;
                const int d1 = (message >> 8) & 0xFF;
                const int d2 = message & 0xFF;
                if (g_effect->type == TONEWIRE_EFFECT_VST3) {
                    switch (type) {
                        case 1: tonewire_vst3_note_on(g_effect, chan, d1, d2); break;
                        case 0: tonewire_vst3_note_off(g_effect, chan, d1); break;
                        case 3: tonewire_vst3_pitch_bend(g_effect, d1 | (d2 << 7)); break;
                        default: break;
                    }
                } else {
                    switch (type) {
                        case 1: tonewire_clap_note_on(g_effect, chan, d1, d2); break;
                        case 0: tonewire_clap_note_off(g_effect, chan, d1); break;
                        case 2: tonewire_clap_control_change(g_effect, chan, d1, d2); break;
                        case 3: tonewire_clap_pitch_bend(g_effect, chan, d1 | (d2 << 7)); break;
                        case 4: tonewire_clap_all_notes_off(g_effect, chan); break;
                        default: break;
                    }
                }
            }

            tonewire_effect_process(g_effect, g_shared->left, g_shared->right, frames);
        }

        atomic_store_explicit(&g_shared->reply, request, memory_order_release);
    }

    /* Leaving the run loop ends the process; the parent is already gone or going. */
    tonewire_platform_stop_run_loop();
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 6) {
        fprintf(stderr, "tonewire-plugin-host: expected shm, sem, path, id, instrument\n");
        return 2;
    }

    const char *shm_name = argv[1];
    const char *sem_name = argv[2];
    const char *search_path = argv[3];
    const char *plugin_id = argv[4];
    const int as_instrument = atoi(argv[5]);

    const int fd = shm_open(shm_name, O_RDWR, 0600);
    if (fd < 0) {
        fprintf(stderr, "tonewire-plugin-host: cannot open shared memory %s\n", shm_name);
        return 3;
    }

    g_shared = (tonewire_bridge_shared *)mmap(NULL, sizeof(tonewire_bridge_shared),
                                            PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (g_shared == MAP_FAILED) {
        fprintf(stderr, "tonewire-plugin-host: cannot map shared memory\n");
        return 3;
    }

    if (g_shared->protocol_version != TONEWIRE_BRIDGE_PROTOCOL_VERSION) {
        /* A stale binary reading a different layout would produce nonsense that looks
         * like a plugin bug. Refuse instead. */
        fprintf(stderr, "tonewire-plugin-host: protocol %u, expected %u\n",
                g_shared->protocol_version, TONEWIRE_BRIDGE_PROTOCOL_VERSION);
        atomic_store(&g_shared->failed, 1);
        return 4;
    }

    g_wake = sem_open(sem_name, 0);
    if (g_wake == SEM_FAILED) {
        fprintf(stderr, "tonewire-plugin-host: cannot open semaphore %s\n", sem_name);
        atomic_store(&g_shared->failed, 1);
        return 3;
    }

    tonewire_clap_set_search_path(search_path);
    tonewire_vst3_set_search_path(search_path);

    /* Same prefix convention as the engine: only VST3 ids are marked. */
    if (strncmp(plugin_id, "vst3:", 5) == 0) {
        g_effect = tonewire_vst3_create(plugin_id + 5, as_instrument, g_shared->sample_rate,
                                      g_shared->max_frames);
    } else if (as_instrument) {
        g_effect = tonewire_clap_create_instrument(plugin_id, g_shared->sample_rate,
                                                 g_shared->max_frames);
    } else {
        g_effect = tonewire_clap_create(plugin_id, g_shared->sample_rate, g_shared->max_frames);
    }

    if (!g_effect) {
        fprintf(stderr, "tonewire-plugin-host: %s would not load\n", plugin_id);
        atomic_store(&g_shared->failed, 1);
        /* Answer anyway, so a parent already waiting stops waiting. */
        atomic_store_explicit(&g_shared->reply, atomic_load(&g_shared->request),
                              memory_order_release);
        return 5;
    }

    const int has_editor = g_effect->type == TONEWIRE_EFFECT_VST3
                               ? tonewire_vst3_gui_available(g_effect)
                               : tonewire_clap_gui_available(g_effect);
    atomic_store_explicit(&g_shared->editor_available, has_editor, memory_order_release);
    atomic_store_explicit(&g_shared->ready, 1, memory_order_release);

    pthread_t worker;
    if (pthread_create(&worker, NULL, render_loop, NULL) != 0) {
        fprintf(stderr, "tonewire-plugin-host: cannot start the render thread\n");
        atomic_store(&g_shared->failed, 1);
        return 6;
    }

    /* The main thread becomes the run loop, so the plugin's editor has somewhere to live
     * and every [main-thread] call in the hosts below has somewhere to go. */
    tonewire_platform_run_loop();

    pthread_join(worker, NULL);
    tonewire_effect_destroy(g_effect);
    sem_close(g_wake);
    munmap(g_shared, sizeof(tonewire_bridge_shared));
    return 0;
}
