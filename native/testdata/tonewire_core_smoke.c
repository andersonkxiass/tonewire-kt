// SPDX-License-Identifier: MIT
/*
 * The portable engine on its own: no FluidSynth, no plugins, no JVM. A source written
 * here (a constant level per held note, on that note's channel) is driven through the
 * engine offline and then through the real output device, and the meters say whether the
 * note arrived on its own strip at its own sample.
 *
 * Built and run by check-portable-linux.sh, which is what proves the engine is not tied
 * to macOS. Exits non-zero on the first failure.
 */

#define _POSIX_C_SOURCE 199309L /* nanosleep, for the test only */

#include "../tonewire_engine.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define CHANNELS 16

typedef struct {
    int held[CHANNELS];
} fake_synth;

static int fake_process(void *context, int frames, int nfx, float **fx, int nout, float **out) {
    (void)nfx;
    (void)fx;
    fake_synth *s = (fake_synth *)context;
    for (int c = 0; c < nout / 2 && c < CHANNELS; c++) {
        const float level = 0.1f * (float)s->held[c];
        for (int i = 0; i < frames; i++) {
            out[c * 2][i] += level;
            out[c * 2 + 1][i] += level;
        }
    }
    return 0;
}

static void fake_note_on(void *context, int channel, int key, int velocity) {
    (void)key;
    if (velocity > 0) ((fake_synth *)context)->held[channel]++;
}

static void fake_note_off(void *context, int channel, int key) {
    (void)key;
    fake_synth *s = (fake_synth *)context;
    if (s->held[channel] > 0) s->held[channel]--;
}

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } else { printf("ok: " __VA_ARGS__); printf("\n"); } } while (0)

static int32_t note_on(int channel, int key, int velocity) {
    return (1 << 24) | (channel << 16) | (key << 8) | velocity;
}

static void sleep_ms(int ms) {
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

int main(void) {
    fake_synth state;
    memset(&state, 0, sizeof(state));
    tonewire_synth synth = {0};
    synth.context = &state;
    synth.process = fake_process;
    synth.note_on = fake_note_on;
    synth.note_off = fake_note_off;

    void *engine = tonewire_engine_create_with_synth(&synth, CHANNELS, 0, 512, 48000.0);
    CHECK(engine != NULL, "the engine takes a source of its own");
    if (!engine) return 1;

    /* Offline: a note at sample 100 of the first block, on channel 3. */
    float left[512], right[512];
    int64_t at = 100;
    int32_t message = note_on(3, 60, 100);
    CHECK(tonewire_engine_schedule(engine, &at, &message, 1) == 1, "a note is queued");
    CHECK(tonewire_engine_render_offline(engine, 512, NULL, left, right, NULL, NULL) == 512,
          "an offline block renders");
    CHECK(left[99] == 0.0f && fabsf(left[100] - 0.1f) < 1e-6f,
          "the note starts on its sample (%f before, %f on)", left[99], left[100]);
    CHECK(fabsf(tonewire_engine_peak(engine, 3) - 0.1f) < 1e-6f && tonewire_engine_peak(engine, 4) == 0.0f,
          "it sounds on channel 3's strip and nowhere else");

    tonewire_engine_set_gain(engine, 3, 0.5f);
    tonewire_engine_render_offline(engine, 512, NULL, left, right, NULL, NULL);
    CHECK(fabsf(left[0] - 0.05f) < 1e-6f, "the fader scales it (%f)", left[0]);

    /* A built-in insert, which needs no plugin host. */
    CHECK(tonewire_engine_set_insert(engine, 3, 0, 4) == 0, "a built-in overdrive goes in a slot");
    CHECK(tonewire_engine_set_insert_plugin(engine, 3, 1, "anything") != 0,
          "a plugin is refused where there is no plugin host");

    /* The device: whatever this machine has, down to miniaudio's null backend. */
    const int started = tonewire_engine_start(engine);
    CHECK(started == 0, "the output device starts");
    if (started == 0) {
        const int64_t before = tonewire_engine_sample_position(engine);
        sleep_ms(300);
        const int64_t after = tonewire_engine_sample_position(engine);
        CHECK(after - before > 4800, "the device clock runs (%lld -> %lld)", (long long)before, (long long)after);
        CHECK(tonewire_engine_peak(engine, 3) > 0.0f, "the device renders the held note");
        CHECK(tonewire_engine_render_offline(engine, 512, NULL, left, right, NULL, NULL) == -1,
              "offline rendering is refused while the device runs");
        tonewire_engine_stop(engine);
    }

    tonewire_engine_destroy(engine);
    printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
