// SPDX-License-Identifier: MIT
/*
 * See tonewire_tracks.h.
 *
 * Two sets of state. What the audio thread plays from is its own and unguarded. What the
 * control side asks for is in `want`, under `lock`, which the audio thread only ever tries:
 * it takes everything asked for at the top of a render, or next time if the lock is held.
 * A clip it stops using goes to `retired` under the same lock, for the control side to
 * free, since freeing is not for the audio thread.
 */

#include "tonewire_tracks.h"
#include "tonewire_engine.h"
#include "tonewire_lock.h"
#include "tonewire_synth.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define MAX_TRACKS 32
#define FADE_MS 5.0

/* ---- clips ------------------------------------------------------------------ */

struct tonewire_clip {
    atomic_int refs;
    int channels;
    int64_t frames;
    float *data[2]; /* a mono clip's are the same */
};

tonewire_clip *tonewire_clip_create(int64_t frames, int channels) {
    if (frames <= 0 || (channels != 1 && channels != 2)) return NULL;
    if ((uint64_t)frames > SIZE_MAX / sizeof(float) / 2) return NULL;
    tonewire_clip *c = (tonewire_clip *)calloc(1, sizeof(tonewire_clip));
    if (!c) return NULL;
    c->data[0] = (float *)calloc((size_t)frames * (size_t)channels, sizeof(float));
    if (!c->data[0]) {
        free(c);
        return NULL;
    }
    c->data[1] = channels == 2 ? c->data[0] + frames : c->data[0];
    c->frames = frames;
    c->channels = channels;
    atomic_init(&c->refs, 1);
    return c;
}

void tonewire_clip_release(tonewire_clip *c) {
    if (!c || atomic_fetch_sub(&c->refs, 1) != 1) return;
    free(c->data[0]);
    free(c);
}

static int clip_span(const tonewire_clip *c, int64_t at, int count) {
    if (!c || at < 0 || count <= 0 || at >= c->frames) return 0;
    return c->frames - at < count ? (int)(c->frames - at) : count;
}

int tonewire_clip_write(tonewire_clip *c, int64_t at, const float *left, const float *right, int count) {
    const int n = left ? clip_span(c, at, count) : 0;
    if (n == 0) return 0;
    if (c->channels == 2) {
        memcpy(c->data[0] + at, left, (size_t)n * sizeof(float));
        memcpy(c->data[1] + at, right ? right : left, (size_t)n * sizeof(float));
    } else if (right) {
        for (int i = 0; i < n; i++) c->data[0][at + i] = 0.5f * (left[i] + right[i]);
    } else {
        memcpy(c->data[0] + at, left, (size_t)n * sizeof(float));
    }
    return n;
}

int tonewire_clip_read(const tonewire_clip *c, int64_t at, float *left, float *right, int count) {
    const int n = left ? clip_span(c, at, count) : 0;
    if (n == 0) return 0;
    memcpy(left, c->data[0] + at, (size_t)n * sizeof(float));
    if (right) memcpy(right, c->data[1] + at, (size_t)n * sizeof(float));
    return n;
}

/* ---- the player ---------------------------------------------------------------- */

struct tonewire_tracks {
    atomic_int refs;
    atomic_int attached; /* an engine plays it */
    int count;
    double sample_rate;
    int fade;            /* frames */

    /* Under `lock`. */
    tonewire_lock lock;
    struct {
        tonewire_clip *clip[MAX_TRACKS];
        int clip_set[MAX_TRACKS];
        int play; /* -1 nothing asked, 0 pause, 1 play */
        int seek_set;
        int64_t seek;
        int64_t loop_start, loop_end;
    } want;
    tonewire_clip *retired[MAX_TRACKS];
    int64_t clip_frames[MAX_TRACKS]; /* of the clips last set, taken up or not */

    /* The audio thread's. */
    tonewire_clip *clip[MAX_TRACKS];
    int64_t length;
    int64_t pos;
    int64_t loop_start, loop_end;
    int playing;
    int fade_in;         /* frames of the fade in done; `fade` when it is over */
    /* After a jump or a stop, what was playing carries on from where it was, fading out. */
    int64_t ghost_pos;
    float ghost_level;
    int ghost_left;

    /* What the audio thread reports. */
    _Atomic int64_t pos_now;
    atomic_int playing_now;
};

static void publish(tonewire_tracks *p) {
    atomic_store_explicit(&p->pos_now, p->pos, memory_order_relaxed);
    atomic_store_explicit(&p->playing_now, p->playing, memory_order_relaxed);
}

static void leave_ghost(tonewire_tracks *p) {
    p->ghost_pos = p->pos;
    p->ghost_level = (float)p->fade_in / (float)p->fade;
    p->ghost_left = p->fade;
}

/* Fades in, except from the very beginning out of silence: a recording starts as it was
 * recorded. Over a ghost it always does, or the two would add up to twice the level. */
static void enter_at(tonewire_tracks *p, int64_t pos) {
    p->pos = pos;
    p->fade_in = pos == 0 && p->ghost_left == 0 ? p->fade : 0;
}

/* Take up what was asked for. Audio thread. */
static void take_wanted(tonewire_tracks *p) {
    if (!tonewire_lock_try(&p->lock)) return;
    int changed = 0;
    for (int t = 0; t < p->count; t++) {
        if (!p->want.clip_set[t]) continue;
        /* Empty: setting this clip emptied it, and nothing was retired since. */
        p->retired[t] = p->clip[t];
        p->clip[t] = p->want.clip[t];
        p->want.clip[t] = NULL;
        p->want.clip_set[t] = 0;
        changed = 1;
    }
    if (changed) {
        p->length = 0;
        for (int t = 0; t < p->count; t++) {
            if (p->clip[t] && p->clip[t]->frames > p->length) p->length = p->clip[t]->frames;
        }
    }
    p->loop_start = p->want.loop_start;
    p->loop_end = p->want.loop_end;
    if (p->want.seek_set) {
        if (p->playing) leave_ghost(p);
        enter_at(p, p->want.seek);
        p->want.seek_set = 0;
    }
    if (p->want.play == 1 && !p->playing) {
        enter_at(p, p->pos >= p->length ? 0 : p->pos);
        p->playing = 1;
    } else if (p->want.play == 0 && p->playing) {
        leave_ghost(p);
        p->playing = 0;
    }
    p->want.play = -1;
    publish(p);
    tonewire_lock_release(&p->lock);
}

/* Mixes `frames` of every track from `pos` into the strips, the gain moving by `step`. */
static void mix(tonewire_tracks *p, float **out, int tracks, int offset, int64_t pos, int frames,
                float gain, float step) {
    for (int t = 0; t < tracks; t++) {
        const tonewire_clip *c = p->clip[t];
        const int n = clip_span(c, pos, frames);
        for (int side = 0; side < 2 && n > 0; side++) {
            const float *in = c->data[side] + pos;
            float *to = out[t * 2 + side] + offset;
            if (gain == 1.0f && step == 0.0f) {
                for (int i = 0; i < n; i++) to[i] += in[i];
            } else {
                for (int i = 0; i < n; i++) to[i] += in[i] * (gain + step * (float)i);
            }
        }
    }
}

static int render(void *context, int frames, int nfx, float **fx, int nout, float **out) {
    (void)nfx;
    (void)fx;
    tonewire_tracks *p = (tonewire_tracks *)context;
    const int tracks = p->count < nout / 2 ? p->count : nout / 2;
    const float per_frame = 1.0f / (float)p->fade;
    take_wanted(p);

    int done = 0;
    while (done < frames && (p->playing || p->ghost_left > 0)) {
        /* As far as nothing changes: to the end, the loop point, or the end of a fade. */
        int n = frames - done;
        int64_t end = 0;
        int looping = 0;
        if (p->playing) {
            const int64_t loop_end = p->loop_end < p->length ? p->loop_end : p->length;
            looping = p->loop_start < loop_end && p->pos < loop_end;
            end = looping ? loop_end : p->length;
            if (p->pos >= end) {
                p->playing = 0;
                continue;
            }
            if (end - p->pos < n) n = (int)(end - p->pos);
            if (p->fade_in < p->fade && p->fade - p->fade_in < n) n = p->fade - p->fade_in;
        }
        if (p->ghost_left > 0) {
            if (p->ghost_left < n) n = p->ghost_left;
            const float step = -p->ghost_level * per_frame;
            mix(p, out, tracks, done, p->ghost_pos, n, -step * (float)p->ghost_left, step);
            p->ghost_pos += n;
            p->ghost_left -= n;
        }
        if (p->playing) {
            const int fading = p->fade_in < p->fade;
            mix(p, out, tracks, done, p->pos, n, fading ? (float)p->fade_in * per_frame : 1.0f,
                fading ? per_frame : 0.0f);
            if (fading) p->fade_in += n;
            p->pos += n;
            if (p->pos == end) {
                if (looping) {
                    /* Nothing follows the last frame, so there is nothing to fade out:
                     * a whole clip repeats exactly. */
                    if (end < p->length) leave_ghost(p);
                    enter_at(p, p->loop_start);
                } else {
                    p->playing = 0;
                }
            }
        }
        done += n;
    }
    publish(p);
    return 0;
}

static void detach(void *context) {
    tonewire_tracks *p = (tonewire_tracks *)context;
    atomic_store(&p->attached, 0);
    tonewire_tracks_release(p);
}

void *tonewire_tracks_create_engine(tonewire_tracks *p, int capacity) {
    if (!p) return NULL;
    int expected = 0;
    if (!atomic_compare_exchange_strong(&p->attached, &expected, 1)) return NULL;
    atomic_fetch_add(&p->refs, 1);
    tonewire_synth source = {0};
    source.context = p;
    source.process = render;
    source.release = detach;
    void *engine = tonewire_engine_create_with_synth(&source, p->count, 0, capacity, p->sample_rate);
    if (!engine) detach(p);
    return engine;
}

tonewire_tracks *tonewire_tracks_create(int tracks, double sample_rate) {
    if (tracks < 1 || tracks > MAX_TRACKS || !(sample_rate > 0.0)) return NULL;
    tonewire_tracks *p = (tonewire_tracks *)calloc(1, sizeof(tonewire_tracks));
    if (!p) return NULL;
    p->count = tracks;
    p->sample_rate = sample_rate;
    p->fade = (int)(FADE_MS * sample_rate / 1000.0);
    if (p->fade < 1) p->fade = 1;
    p->fade_in = p->fade;
    p->want.play = -1;
    tonewire_lock_init(&p->lock);
    atomic_init(&p->refs, 1);
    atomic_init(&p->attached, 0);
    atomic_init(&p->pos_now, 0);
    atomic_init(&p->playing_now, 0);
    return p;
}

void tonewire_tracks_release(tonewire_tracks *p) {
    if (!p || atomic_fetch_sub(&p->refs, 1) != 1) return;
    for (int t = 0; t < p->count; t++) {
        tonewire_clip_release(p->clip[t]);
        tonewire_clip_release(p->want.clip[t]);
        tonewire_clip_release(p->retired[t]);
    }
    tonewire_lock_destroy(&p->lock);
    free(p);
}

static int64_t length_locked(const tonewire_tracks *p) {
    int64_t length = 0;
    for (int t = 0; t < p->count; t++) {
        if (p->clip_frames[t] > length) length = p->clip_frames[t];
    }
    return length;
}

int tonewire_tracks_set_clip(tonewire_tracks *p, int track, tonewire_clip *clip) {
    if (!p || track < 0 || track >= p->count) return -1;
    if (clip) atomic_fetch_add(&clip->refs, 1);
    tonewire_lock_acquire(&p->lock);
    tonewire_clip *retired = p->retired[track];
    tonewire_clip *untaken = p->want.clip[track];
    p->retired[track] = NULL;
    p->want.clip[track] = clip;
    p->want.clip_set[track] = 1;
    p->clip_frames[track] = clip ? clip->frames : 0;
    tonewire_lock_release(&p->lock);
    tonewire_clip_release(retired);
    tonewire_clip_release(untaken);
    return 0;
}

static void want_play(tonewire_tracks *p, int play) {
    if (!p) return;
    tonewire_lock_acquire(&p->lock);
    p->want.play = play;
    tonewire_lock_release(&p->lock);
}

void tonewire_tracks_play(tonewire_tracks *p) { want_play(p, 1); }
void tonewire_tracks_pause(tonewire_tracks *p) { want_play(p, 0); }

void tonewire_tracks_seek(tonewire_tracks *p, int64_t frame) {
    if (!p) return;
    tonewire_lock_acquire(&p->lock);
    const int64_t length = length_locked(p);
    p->want.seek = frame < 0 ? 0 : (frame > length ? length : frame);
    p->want.seek_set = 1;
    tonewire_lock_release(&p->lock);
}

int tonewire_tracks_set_loop(tonewire_tracks *p, int64_t start, int64_t end) {
    if (!p) return -1;
    if (end <= start) start = end = 0;
    else if (start < 0 || end - start < p->fade) return -1;
    tonewire_lock_acquire(&p->lock);
    p->want.loop_start = start;
    p->want.loop_end = end;
    tonewire_lock_release(&p->lock);
    return 0;
}

int64_t tonewire_tracks_position(tonewire_tracks *p) {
    if (!p) return 0;
    tonewire_clip *retired[MAX_TRACKS];
    tonewire_lock_acquire(&p->lock);
    const int64_t at = p->want.seek_set ? p->want.seek
                                        : atomic_load_explicit(&p->pos_now, memory_order_relaxed);
    /* A player's position is polled, which makes this a good moment to free what the
     * audio thread has let go of: a song is tens of megabytes. */
    memcpy(retired, p->retired, sizeof retired);
    memset(p->retired, 0, sizeof p->retired);
    tonewire_lock_release(&p->lock);
    for (int t = 0; t < p->count; t++) tonewire_clip_release(retired[t]);
    return at;
}

int tonewire_tracks_is_playing(tonewire_tracks *p) {
    if (!p) return 0;
    tonewire_lock_acquire(&p->lock);
    const int playing = p->want.play >= 0 ? p->want.play
                                          : atomic_load_explicit(&p->playing_now, memory_order_relaxed);
    tonewire_lock_release(&p->lock);
    return playing;
}

int64_t tonewire_tracks_length(tonewire_tracks *p) {
    if (!p) return 0;
    tonewire_lock_acquire(&p->lock);
    const int64_t length = length_locked(p);
    tonewire_lock_release(&p->lock);
    return length;
}
