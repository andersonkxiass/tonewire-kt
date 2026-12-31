// SPDX-License-Identifier: MIT
/*
 * tonewire_nam — a Neural Amp Modeler model, or a cabinet impulse response, behind a C face.
 *
 * NeuralAmpModelerCore is C++ and throws; everything that crosses this header is C and
 * never does. Loading (parse, allocate, prewarm) is slow and happens on a control thread;
 * process() is what the audio callback calls, and allocates nothing.
 *
 * The same loader takes both kinds of file: a `.nam` capture of an amp or pedal, and a
 * mono/stereo `.wav` impulse response, which NAM turns into a linear model and resamples
 * to the stream's rate. Either way the result here is mono in, mono out (a stereo IR's
 * left channel).
 *
 * Sources: fetched by fetch-nam-sources.sh; see THIRD_PARTY_NOTICES.md (repository root).
 */
#ifndef TONEWIRE_NAM_H
#define TONEWIRE_NAM_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tonewire_nam tonewire_nam;
struct tonewire_effect;

/*
 * Loads `path` for a stream at `sample_rate` handing blocks of at most `max_frames`.
 * Returns NULL on failure with a message in `error` (UTF-8, truncated to capacity).
 */
tonewire_nam *tonewire_nam_load(const char *path, double sample_rate, int max_frames,
                            char *error, int error_capacity);

void tonewire_nam_free(tonewire_nam *model);

/* In place, mono. Frames beyond max_frames are processed in chunks. Real-time safe. */
void tonewire_nam_process(tonewire_nam *model, float *samples, int frames);

/* The rate the model was trained at, or -1 when the file does not say. */
double tonewire_nam_expected_rate(const tonewire_nam *model);

/*
 * 1 when the model will sound as it was captured at this stream's rate: it either matches
 * or adapts (impulse responses do). 0 means it will run, but pitched and voiced wrong.
 */
int tonewire_nam_rate_ok(const tonewire_nam *model);

/* 1 if the file is an impulse response (a .wav) rather than a capture. */
int tonewire_nam_is_impulse_response(const tonewire_nam *model);

/*
 * The linear gain that brings this model's typical output to -18 dBFS, the level NAM's
 * own plugin normalizes to. 1 when the model does not know how loud it is.
 */
float tonewire_nam_normalizing_gain(const tonewire_nam *model);

/*
 * An insert from a plugin id "nam:<path>": the capture at <path> (or an impulse response,
 * if it ends in .wav), the strip summed to mono through it, normalized as NAM's plugin
 * does, and sent to both sides. Null (and why, on stderr) if the file will not load.
 */
int tonewire_nam_is_id(const char *plugin_id);

/* For a slimmable capture (an A2 file carries a Lite and a Full model): 0 .. 1, the
 * smallest to the largest. Returns 0 if the capture is not slimmable. Not on the audio
 * thread. An insert id may end in "|size=<0..1>" to load at that size. */
int tonewire_nam_set_size(tonewire_nam *model, double size);
struct tonewire_effect *tonewire_nam_effect_create(const char *plugin_id, double sample_rate, unsigned int max_frames);

#ifdef __cplusplus
}
#endif

#endif
