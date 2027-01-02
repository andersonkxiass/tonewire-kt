// SPDX-License-Identifier: MIT
/*
 * JNI for Android: the engine, the effects, the track player and the FluidLite source, as io.github.andersonkxiass.
 * tonewire.TonewireJni sees them. Handles cross as jlong. Every call is control-side;
 * nothing here runs on the audio thread.
 */

#include "tonewire_chain.h"
#include "tonewire_engine.h"
#include "tonewire_synth_fluidlite.h"
#include "tonewire_tracks.h"

#include <jni.h>
#include <stdint.h>

#define FN(name) Java_io_github_andersonkxiass_tonewire_TonewireJni_##name
#define PTR(h) ((void *)(intptr_t)(h))

/* ---- FluidLite ---------------------------------------------------------- */

JNIEXPORT jlong JNICALL FN(fluidliteCreate)(JNIEnv *env, jobject thiz, jdouble rate, jint polyphony) {
    (void)env; (void)thiz;
    return (jlong)(intptr_t)tonewire_fluidlite_create(rate, polyphony);
}

JNIEXPORT void JNICALL FN(fluidliteDestroy)(JNIEnv *env, jobject thiz, jlong synth) {
    (void)env; (void)thiz;
    tonewire_fluidlite_destroy(PTR(synth));
}

JNIEXPORT jint JNICALL FN(fluidliteLoad)(JNIEnv *env, jobject thiz, jlong synth, jstring path,
                                         jint bank, jint program) {
    (void)thiz;
    const char *chars = (*env)->GetStringUTFChars(env, path, NULL);
    if (!chars) return -1;
    const int font = tonewire_fluidlite_load(PTR(synth), chars, bank, program);
    (*env)->ReleaseStringUTFChars(env, path, chars);
    return font;
}

JNIEXPORT void JNICALL FN(fluidliteSetGain)(JNIEnv *env, jobject thiz, jlong synth, jfloat gain) {
    (void)env; (void)thiz;
    tonewire_fluidlite_set_gain(PTR(synth), gain);
}

JNIEXPORT void JNICALL FN(fluidliteSetReverb)(JNIEnv *env, jobject thiz, jlong synth, jdouble size,
                                              jdouble damping, jdouble width, jdouble level) {
    (void)env; (void)thiz;
    tonewire_fluidlite_set_reverb(PTR(synth), size, damping, width, level);
}

JNIEXPORT void JNICALL FN(fluidliteSetChorus)(JNIEnv *env, jobject thiz, jlong synth, jboolean on) {
    (void)env; (void)thiz;
    tonewire_fluidlite_set_chorus(PTR(synth), on ? 1 : 0);
}

JNIEXPORT jint JNICALL FN(fluidliteActiveVoices)(JNIEnv *env, jobject thiz, jlong synth) {
    (void)env; (void)thiz;
    return tonewire_fluidlite_active_voices(PTR(synth));
}

JNIEXPORT jint JNICALL FN(fluidliteDropped)(JNIEnv *env, jobject thiz, jlong synth) {
    (void)env; (void)thiz;
    return tonewire_fluidlite_dropped(PTR(synth));
}

/* ---- effects, over buffers ------------------------------------------------ */

/* A chain's description, pinned while it is read. */
typedef struct {
    jintArray types, indices;
    jfloatArray values;
    jint *t, *i;
    jfloat *v;
    jsize count, params;
} chain_args;

static int chain_args_get(JNIEnv *env, chain_args *a) {
    a->count = (*env)->GetArrayLength(env, a->types);
    a->params = (*env)->GetArrayLength(env, a->indices);
    if ((*env)->GetArrayLength(env, a->values) < a->params) a->params = (*env)->GetArrayLength(env, a->values);
    a->t = (*env)->GetIntArrayElements(env, a->types, NULL);
    a->i = a->t ? (*env)->GetIntArrayElements(env, a->indices, NULL) : NULL;
    a->v = a->i ? (*env)->GetFloatArrayElements(env, a->values, NULL) : NULL;
    return a->v != NULL;
}

static void chain_args_release(JNIEnv *env, chain_args *a) {
    if (a->v) (*env)->ReleaseFloatArrayElements(env, a->values, a->v, JNI_ABORT);
    if (a->i) (*env)->ReleaseIntArrayElements(env, a->indices, a->i, JNI_ABORT);
    if (a->t) (*env)->ReleaseIntArrayElements(env, a->types, a->t, JNI_ABORT);
}

JNIEXPORT jlong JNICALL FN(effectCreate)(JNIEnv *env, jobject thiz, jint type, jdouble rate) {
    (void)env; (void)thiz;
    return (jlong)(intptr_t)tonewire_effect_create(type, rate);
}

JNIEXPORT jlong JNICALL FN(effectCreateChain)(JNIEnv *env, jobject thiz, jintArray types, jintArray indices,
                                              jfloatArray values, jdouble rate) {
    (void)thiz;
    chain_args a = {.types = types, .indices = indices, .values = values};
    tonewire_effect *effect = NULL;
    if (chain_args_get(env, &a)) {
        effect = tonewire_chain_create((const int *)a.t, a.count, (const int *)a.i, a.v, a.params, rate);
    }
    chain_args_release(env, &a);
    return (jlong)(intptr_t)effect;
}

JNIEXPORT void JNICALL FN(effectDestroy)(JNIEnv *env, jobject thiz, jlong effect) {
    (void)env; (void)thiz;
    tonewire_effect_destroy(PTR(effect));
}

JNIEXPORT void JNICALL FN(effectSetParam)(JNIEnv *env, jobject thiz, jlong effect, jint param, jfloat value) {
    (void)env; (void)thiz;
    tonewire_effect_set_param(PTR(effect), param, value);
}

/* Copied through the stack a piece at a time: a whole song may come in one array, and
 * pinning or duplicating that would stall the collector or double the memory. */
#define PROCESS_BLOCK 1024

JNIEXPORT void JNICALL FN(effectProcess)(JNIEnv *env, jobject thiz, jlong effect, jfloatArray left,
                                         jfloatArray right, jint frames) {
    (void)thiz;
    float l[PROCESS_BLOCK], r[PROCESS_BLOCK];
    for (jint done = 0; done < frames; done += PROCESS_BLOCK) {
        const jint n = frames - done < PROCESS_BLOCK ? frames - done : PROCESS_BLOCK;
        (*env)->GetFloatArrayRegion(env, left, done, n, l);
        (*env)->GetFloatArrayRegion(env, right, done, n, r);
        if ((*env)->ExceptionCheck(env)) return;
        tonewire_effect_process(PTR(effect), l, r, n);
        (*env)->SetFloatArrayRegion(env, left, done, n, l);
        (*env)->SetFloatArrayRegion(env, right, done, n, r);
    }
}

JNIEXPORT void JNICALL FN(effectReset)(JNIEnv *env, jobject thiz, jlong effect) {
    (void)env; (void)thiz;
    tonewire_effect_reset(PTR(effect));
}

JNIEXPORT jint JNICALL FN(effectLatency)(JNIEnv *env, jobject thiz, jlong effect) {
    (void)env; (void)thiz;
    return tonewire_effect_latency(PTR(effect));
}

/* ---- clips and the track player ------------------------------------------- */

JNIEXPORT jlong JNICALL FN(clipCreate)(JNIEnv *env, jobject thiz, jlong frames, jint channels) {
    (void)env; (void)thiz;
    return (jlong)(intptr_t)tonewire_clip_create(frames, channels);
}

JNIEXPORT void JNICALL FN(clipRelease)(JNIEnv *env, jobject thiz, jlong clip) {
    (void)env; (void)thiz;
    tonewire_clip_release(PTR(clip));
}

JNIEXPORT jint JNICALL FN(clipWrite)(JNIEnv *env, jobject thiz, jlong clip, jlong at, jfloatArray left,
                                     jfloatArray right, jint count) {
    (void)thiz;
    float l[PROCESS_BLOCK], r[PROCESS_BLOCK];
    jint done = 0;
    while (done < count) {
        const jint n = count - done < PROCESS_BLOCK ? count - done : PROCESS_BLOCK;
        (*env)->GetFloatArrayRegion(env, left, done, n, l);
        if (right) (*env)->GetFloatArrayRegion(env, right, done, n, r);
        if ((*env)->ExceptionCheck(env)) return done;
        const int written = tonewire_clip_write(PTR(clip), at + done, l, right ? r : NULL, n);
        done += written;
        if (written < n) break;
    }
    return done;
}

JNIEXPORT jint JNICALL FN(clipRead)(JNIEnv *env, jobject thiz, jlong clip, jlong at, jfloatArray left,
                                    jfloatArray right, jint count) {
    (void)thiz;
    float l[PROCESS_BLOCK], r[PROCESS_BLOCK];
    jint done = 0;
    while (done < count) {
        const jint n = count - done < PROCESS_BLOCK ? count - done : PROCESS_BLOCK;
        const int got = tonewire_clip_read(PTR(clip), at + done, l, r, n);
        if (got == 0) break;
        (*env)->SetFloatArrayRegion(env, left, done, got, l);
        if (right) (*env)->SetFloatArrayRegion(env, right, done, got, r);
        if ((*env)->ExceptionCheck(env)) return done;
        done += got;
    }
    return done;
}

JNIEXPORT jlong JNICALL FN(tracksCreate)(JNIEnv *env, jobject thiz, jint tracks, jdouble rate) {
    (void)env; (void)thiz;
    return (jlong)(intptr_t)tonewire_tracks_create(tracks, rate);
}

JNIEXPORT void JNICALL FN(tracksRelease)(JNIEnv *env, jobject thiz, jlong p) {
    (void)env; (void)thiz;
    tonewire_tracks_release(PTR(p));
}

JNIEXPORT jlong JNICALL FN(tracksCreateEngine)(JNIEnv *env, jobject thiz, jlong p, jint capacity) {
    (void)env; (void)thiz;
    return (jlong)(intptr_t)tonewire_tracks_create_engine(PTR(p), capacity);
}

JNIEXPORT jint JNICALL FN(tracksSetClip)(JNIEnv *env, jobject thiz, jlong p, jint track, jlong clip) {
    (void)env; (void)thiz;
    return tonewire_tracks_set_clip(PTR(p), track, PTR(clip));
}

JNIEXPORT void JNICALL FN(tracksPlay)(JNIEnv *env, jobject thiz, jlong p) {
    (void)env; (void)thiz;
    tonewire_tracks_play(PTR(p));
}

JNIEXPORT void JNICALL FN(tracksPause)(JNIEnv *env, jobject thiz, jlong p) {
    (void)env; (void)thiz;
    tonewire_tracks_pause(PTR(p));
}

JNIEXPORT void JNICALL FN(tracksSeek)(JNIEnv *env, jobject thiz, jlong p, jlong frame) {
    (void)env; (void)thiz;
    tonewire_tracks_seek(PTR(p), frame);
}

JNIEXPORT jint JNICALL FN(tracksSetLoop)(JNIEnv *env, jobject thiz, jlong p, jlong start, jlong end) {
    (void)env; (void)thiz;
    return tonewire_tracks_set_loop(PTR(p), start, end);
}

JNIEXPORT jlong JNICALL FN(tracksPosition)(JNIEnv *env, jobject thiz, jlong p) {
    (void)env; (void)thiz;
    return tonewire_tracks_position(PTR(p));
}

JNIEXPORT jboolean JNICALL FN(tracksIsPlaying)(JNIEnv *env, jobject thiz, jlong p) {
    (void)env; (void)thiz;
    return tonewire_tracks_is_playing(PTR(p)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jlong JNICALL FN(tracksLength)(JNIEnv *env, jobject thiz, jlong p) {
    (void)env; (void)thiz;
    return tonewire_tracks_length(PTR(p));
}

/* ---- engine ------------------------------------------------------------- */

JNIEXPORT jlong JNICALL FN(engineCreateFluidLite)(JNIEnv *env, jobject thiz, jlong synth, jint channels,
                                                  jint capacity, jdouble rate) {
    (void)env; (void)thiz;
    tonewire_synth source = {0};
    tonewire_fluidlite_source(PTR(synth), &source);
    if (!source.context) return 0;
    return (jlong)(intptr_t)tonewire_engine_create_with_synth(&source, channels, 0, capacity, rate);
}

JNIEXPORT void JNICALL FN(engineDestroy)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    tonewire_engine_destroy(PTR(e));
}

JNIEXPORT jint JNICALL FN(engineStart)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    return tonewire_engine_start(PTR(e));
}

JNIEXPORT void JNICALL FN(engineStop)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    tonewire_engine_stop(PTR(e));
}

JNIEXPORT jint JNICALL FN(engineStripCount)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    return tonewire_engine_strip_count(PTR(e));
}

JNIEXPORT jint JNICALL FN(engineInsertSlots)(JNIEnv *env, jobject thiz) {
    (void)env; (void)thiz;
    return tonewire_engine_insert_slots();
}

static jint pass_messages(JNIEnv *env, jlong e, jlongArray times, jintArray messages, jint count,
                          int immediate) {
    if (count <= 0) return 0;
    jint *m = (*env)->GetIntArrayElements(env, messages, NULL);
    if (!m) return 0;
    int accepted;
    if (immediate) {
        accepted = tonewire_engine_send(PTR(e), (const int32_t *)m, count);
    } else {
        jlong *t = (*env)->GetLongArrayElements(env, times, NULL);
        accepted = t ? tonewire_engine_schedule(PTR(e), (const int64_t *)t, (const int32_t *)m, count) : 0;
        if (t) (*env)->ReleaseLongArrayElements(env, times, t, JNI_ABORT);
    }
    (*env)->ReleaseIntArrayElements(env, messages, m, JNI_ABORT);
    return accepted;
}

JNIEXPORT jint JNICALL FN(engineSchedule)(JNIEnv *env, jobject thiz, jlong e, jlongArray times,
                                          jintArray messages, jint count) {
    (void)thiz;
    return pass_messages(env, e, times, messages, count, 0);
}

JNIEXPORT jint JNICALL FN(engineSend)(JNIEnv *env, jobject thiz, jlong e, jintArray messages, jint count) {
    (void)thiz;
    return pass_messages(env, e, NULL, messages, count, 1);
}

JNIEXPORT void JNICALL FN(engineClearEvents)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    tonewire_engine_clear_events(PTR(e));
}

JNIEXPORT jlong JNICALL FN(engineSamplePosition)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    return tonewire_engine_sample_position(PTR(e));
}

JNIEXPORT jlong JNICALL FN(engineLateEvents)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    return tonewire_engine_late_events(PTR(e));
}

JNIEXPORT void JNICALL FN(engineSetGain)(JNIEnv *env, jobject thiz, jlong e, jint strip, jfloat v) {
    (void)env; (void)thiz;
    tonewire_engine_set_gain(PTR(e), strip, v);
}

JNIEXPORT void JNICALL FN(engineSetPan)(JNIEnv *env, jobject thiz, jlong e, jint strip, jfloat v) {
    (void)env; (void)thiz;
    tonewire_engine_set_pan(PTR(e), strip, v);
}

JNIEXPORT void JNICALL FN(engineSetMuted)(JNIEnv *env, jobject thiz, jlong e, jint strip, jboolean v) {
    (void)env; (void)thiz;
    tonewire_engine_set_muted(PTR(e), strip, v ? 1 : 0);
}

JNIEXPORT void JNICALL FN(engineSetSoloed)(JNIEnv *env, jobject thiz, jlong e, jint strip, jboolean v) {
    (void)env; (void)thiz;
    tonewire_engine_set_soloed(PTR(e), strip, v ? 1 : 0);
}

JNIEXPORT void JNICALL FN(engineSetMasterGain)(JNIEnv *env, jobject thiz, jlong e, jfloat v) {
    (void)env; (void)thiz;
    tonewire_engine_set_master_gain(PTR(e), v);
}

JNIEXPORT jfloat JNICALL FN(engineMasterGain)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    return tonewire_engine_get_master_gain(PTR(e));
}

JNIEXPORT jfloat JNICALL FN(enginePeak)(JNIEnv *env, jobject thiz, jlong e, jint strip) {
    (void)env; (void)thiz;
    return tonewire_engine_peak(PTR(e), strip);
}

JNIEXPORT jfloat JNICALL FN(engineMasterPeak)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    return tonewire_engine_master_peak(PTR(e));
}

JNIEXPORT void JNICALL FN(engineClearMeters)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    tonewire_engine_clear_meters(PTR(e));
}

JNIEXPORT jdouble JNICALL FN(engineLatencyMs)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    return tonewire_engine_latency_ms(PTR(e));
}

JNIEXPORT jint JNICALL FN(engineXruns)(JNIEnv *env, jobject thiz, jlong e) {
    (void)env; (void)thiz;
    return tonewire_engine_xruns(PTR(e));
}

JNIEXPORT jint JNICALL FN(engineSetInsert)(JNIEnv *env, jobject thiz, jlong e, jint chain, jint slot, jint type) {
    (void)env; (void)thiz;
    return tonewire_engine_set_insert(PTR(e), chain, slot, type);
}

JNIEXPORT jint JNICALL FN(engineSetInsertChain)(JNIEnv *env, jobject thiz, jlong e, jint chain, jint slot,
                                                jintArray types, jintArray indices, jfloatArray values) {
    (void)thiz;
    chain_args a = {.types = types, .indices = indices, .values = values};
    int result = -1;
    if (chain_args_get(env, &a)) {
        result = tonewire_engine_set_insert_chain(PTR(e), chain, slot, (const int *)a.t, a.count,
                                                  (const int *)a.i, a.v, a.params);
    }
    chain_args_release(env, &a);
    return result;
}

JNIEXPORT jint JNICALL FN(engineSetInsertParam)(JNIEnv *env, jobject thiz, jlong e, jint chain, jint slot,
                                                jint param, jfloat value) {
    (void)env; (void)thiz;
    return tonewire_engine_set_insert_param(PTR(e), chain, slot, param, value);
}

JNIEXPORT jint JNICALL FN(engineAllNotesOff)(JNIEnv *env, jobject thiz, jlong e, jint chain) {
    (void)env; (void)thiz;
    return tonewire_engine_all_notes_off(PTR(e), chain);
}
