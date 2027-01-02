// SPDX-License-Identifier: MIT
/*
 * tonewire_tracks - recordings as the engine's sound source.
 *
 * A player holds one clip of audio per track and is a tonewire_synth: each track comes out
 * on the strip of the same number, so a recording goes through the same inserts, faders
 * and meters as a synth's channel. All tracks share one transport.
 *
 * Every call here is control-side and may come from any thread. The audio thread never
 * waits for one: changes are left where it picks them up at the top of its next block,
 * and if it finds them being written it takes them a block later. Starts, stops, seeks and
 * loop points are faded over a few milliseconds, so none of them clicks; a start from the
 * very beginning, out of silence, is not, so what is heard is exactly what was recorded.
 *
 * Clips and players are reference counted: an engine keeps its player, and a player its
 * clips, whatever order their owners let go in.
 */
#ifndef TONEWIRE_TRACKS_H
#define TONEWIRE_TRACKS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- clips: audio in memory ------------------------------------------------- */

typedef struct tonewire_clip tonewire_clip;

/* Silence, `frames` long, of 1 or 2 channels. NULL when that does not fit in memory. */
tonewire_clip *tonewire_clip_create(int64_t frames, int channels);
void tonewire_clip_release(tonewire_clip *clip);

/*
 * Copies `count` frames in or out at frame `at`; returns how many were inside the clip.
 * `right` may be NULL. Writing, a mono clip takes the average of the two; reading, it
 * gives both the same. Fill a clip before playing it: nothing guards a write against the
 * audio thread reading the same frames.
 */
int tonewire_clip_write(tonewire_clip *clip, int64_t at, const float *left, const float *right, int count);
int tonewire_clip_read(const tonewire_clip *clip, int64_t at, float *left, float *right, int count);

/* ---- the player ---------------------------------------------------------------- */

typedef struct tonewire_tracks tonewire_tracks;

/* A player of 1 .. 32 tracks. Clips are played at `sample_rate`, whatever they were
 * recorded at: nothing here resamples. */
tonewire_tracks *tonewire_tracks_create(int tracks, double sample_rate);
void tonewire_tracks_release(tonewire_tracks *player);

/* An engine playing it, at its rate and with a strip per track. NULL if another engine
 * already plays it. */
void *tonewire_tracks_create_engine(tonewire_tracks *player, int capacity);

/* Puts `clip` (or NULL, for none) on `track`. Returns -1 for a track it does not have. */
int tonewire_tracks_set_clip(tonewire_tracks *player, int track, tonewire_clip *clip);

/* From where it is, or from the beginning when it had reached the end. */
void tonewire_tracks_play(tonewire_tracks *player);
void tonewire_tracks_pause(tonewire_tracks *player);
/* Clamped to the length. */
void tonewire_tracks_seek(tonewire_tracks *player, int64_t frame);
/* Repeats [start, end) once the position is before `end`. `end` <= `start` turns it off. A
 * loop shorter than the fade at its seam is refused with -1. */
int tonewire_tracks_set_loop(tonewire_tracks *player, int64_t start, int64_t end);

/* The next frame to be rendered. Ahead of what is heard by the output's latency. */
int64_t tonewire_tracks_position(tonewire_tracks *player);
int tonewire_tracks_is_playing(tonewire_tracks *player);
/* The longest clip's. */
int64_t tonewire_tracks_length(tonewire_tracks *player);

#ifdef __cplusplus
}
#endif

#endif
