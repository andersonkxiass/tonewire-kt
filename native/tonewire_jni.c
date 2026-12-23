// SPDX-License-Identifier: MIT
/*
 * JNI for Android: the engine and the FluidLite source, as io.github.andersonkxiass.
 * tonewire.TonewireJni sees them. Handles cross as jlong. Every call is control-side;
 * nothing here runs on the audio thread.
 */

#include "tonewire_engine.h"
#include "tonewire_synth_fluidlite.h"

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

JNIEXPORT jint JNICALL FN(engineSetInsertParam)(JNIEnv *env, jobject thiz, jlong e, jint chain, jint slot,
                                                jint param, jfloat value) {
    (void)env; (void)thiz;
    return tonewire_engine_set_insert_param(PTR(e), chain, slot, param, value);
}

JNIEXPORT jint JNICALL FN(engineAllNotesOff)(JNIEnv *env, jobject thiz, jlong e, jint chain) {
    (void)env; (void)thiz;
    return tonewire_engine_all_notes_off(PTR(e), chain);
}
